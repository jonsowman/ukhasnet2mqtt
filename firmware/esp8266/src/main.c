#include "ets_sys.h"
#include "osapi.h"
#include "user_interface.h"
#include "eagle_soc.h"
#include "driver/uart_register.h"

#include "link_protocol.h"
#include "net.h"
#include "user_config.h"

#define UKHAS_READY_INTERVAL_MS 500u
#define UKHAS_RX_POLL_MS        1u

static ukhas_link_decoder_t rx_decoder;
static ukhas_link_frame_t rx_frame;
static ukhas_link_frame_t tx_frame;
static uint8_t tx_wire[UKHAS_LINK_MAX_WIRE];

static os_timer_t rx_poll_timer;
static os_timer_t ready_timer;
static bool ready_active;

/*
 * The SDK reserves the last five 4 KiB sectors for RF calibration, PHY init
 * data and system parameters. For a 512 KiB module that starts at sector 123
 * (0x7B000) and runs to the end of flash.
 */
uint32 ICACHE_FLASH_ATTR user_rf_cal_sector_set(void)
{
    enum flash_size_map size_map = system_get_flash_size_map();
    uint32 rf_cal_sec;

    switch (size_map) {
    case FLASH_SIZE_4M_MAP_256_256:
        rf_cal_sec = 128 - 5;
        break;
    case FLASH_SIZE_8M_MAP_512_512:
        rf_cal_sec = 256 - 5;
        break;
    case FLASH_SIZE_16M_MAP_512_512:
    case FLASH_SIZE_16M_MAP_1024_1024:
        rf_cal_sec = 512 - 5;
        break;
    case FLASH_SIZE_32M_MAP_512_512:
    case FLASH_SIZE_32M_MAP_1024_1024:
        rf_cal_sec = 1024 - 5;
        break;
    case FLASH_SIZE_64M_MAP_1024_1024:
        rf_cal_sec = 2048 - 5;
        break;
    case FLASH_SIZE_128M_MAP_1024_1024:
        rf_cal_sec = 4096 - 5;
        break;
    default:
        rf_cal_sec = 0;
        break;
    }
    return rf_cal_sec;
}

static void ICACHE_FLASH_ATTR discard_putc(char c)
{
    (void)c;
}

static void ICACHE_FLASH_ATTR uart0_init(void)
{
    /* UART0 is wired to STM32 USART1: GPIO1 TX, GPIO3 RX. */
    PIN_PULLUP_DIS(PERIPHS_IO_MUX_U0TXD_U);
    PIN_FUNC_SELECT(PERIPHS_IO_MUX_U0TXD_U, FUNC_U0TXD);
    PIN_FUNC_SELECT(PERIPHS_IO_MUX_U0RXD_U, 0);

    uart_div_modify(0, UART_CLK_FREQ / UKHAS_UART_BAUD);

    WRITE_PERI_REG(
        UART_CONF0(0),
        ((3u & UART_BIT_NUM) << UART_BIT_NUM_S) |
        ((1u & UART_STOP_BIT_NUM) << UART_STOP_BIT_NUM_S));

    SET_PERI_REG_MASK(UART_CONF0(0), UART_RXFIFO_RST | UART_TXFIFO_RST);
    CLEAR_PERI_REG_MASK(UART_CONF0(0), UART_RXFIFO_RST | UART_TXFIFO_RST);

    WRITE_PERI_REG(
        UART_CONF1(0),
        ((100u & UART_RXFIFO_FULL_THRHD) << UART_RXFIFO_FULL_THRHD_S) |
        ((2u & UART_RX_TOUT_THRHD) << UART_RX_TOUT_THRHD_S) |
        UART_RX_TOUT_EN |
        ((0x10u & UART_TXFIFO_EMPTY_THRHD) << UART_TXFIFO_EMPTY_THRHD_S));

    WRITE_PERI_REG(UART_INT_CLR(0), 0xFFFFu);
    WRITE_PERI_REG(UART_INT_ENA(0), 0u);
    ETS_UART_INTR_DISABLE();
}

static void ICACHE_FLASH_ATTR uart0_put_byte(uint8_t byte)
{
    while (((READ_PERI_REG(UART_STATUS(0)) >> UART_TXFIFO_CNT_S) &
            UART_TXFIFO_CNT) >= 126u) {
    }
    WRITE_PERI_REG(UART_FIFO(0), byte);
}

static void ICACHE_FLASH_ATTR send_frame(uint8_t type, uint8_t seq, uint8_t flags,
                                         const uint8_t *payload, uint8_t payload_len)
{
    if (payload_len > UKHAS_LINK_MAX_PAYLOAD) {
        return;
    }

    tx_frame.type = type;
    tx_frame.seq = seq;
    tx_frame.flags = flags;
    tx_frame.payload_len = payload_len;
    for (uint8_t i = 0; i < payload_len; i++) {
        tx_frame.payload[i] = payload[i];
    }

    size_t wire_len = ukhas_link_encode(&tx_frame, tx_wire, sizeof(tx_wire));
    for (size_t i = 0; i < wire_len; i++) {
        uart0_put_byte(tx_wire[i]);
    }
}

static void ICACHE_FLASH_ATTR send_ready(void)
{
    ukhas_link_ready_payload_t payload = {
        .protocol_version = UKHAS_LINK_PROTOCOL_VERSION,
        .fw_major = UKHAS_FW_VERSION_MAJOR,
        .fw_minor = UKHAS_FW_VERSION_MINOR,
        .fw_patch = UKHAS_FW_VERSION_PATCH,
    };
    send_frame(UKHAS_MSG_READY, 0, UKHAS_LINK_FLAG_EVENT,
               (const uint8_t *)&payload, sizeof(payload));
}

static void ICACHE_FLASH_ATTR ready_timer_cb(void *arg)
{
    (void)arg;
    send_ready();
}

static uint8_t last_wifi_seq;
static uint8_t last_mqtt_seq;
static uint8_t last_ntp_seq;

static void ICACHE_FLASH_ATTR send_ack(uint8_t seq, uint8_t status)
{
    send_frame(UKHAS_MSG_ACK, seq, UKHAS_LINK_FLAG_RESPONSE, &status, 1);
}

static void ICACHE_FLASH_ATTR send_upload_result(uint8_t seq, uint8_t status)
{
    send_frame(UKHAS_MSG_UPLOAD_RESULT, seq, UKHAS_LINK_FLAG_RESPONSE, &status, 1);
}

static void ICACHE_FLASH_ATTR handle_wifi_set(const uint8_t seq,
                                             const uint8_t *payload,
                                             uint8_t payload_len)
{
    if (payload_len < 2) {
        send_ack(seq, UKHAS_ACK_INVALID);
        return;
    }
    uint8_t ssid_len = payload[0];
    uint8_t pass_len = payload[1];
    if (ssid_len > UKHAS_WIFI_SSID_MAX || pass_len > UKHAS_WIFI_PASS_MAX ||
        (uint16_t)payload_len != (uint16_t)(2u + ssid_len + pass_len)) {
        send_ack(seq, UKHAS_ACK_INVALID);
        return;
    }
    if (seq != 0 && seq == last_wifi_seq) {
        send_ack(seq, UKHAS_ACK_OK);
        return;
    }
    last_wifi_seq = seq;
    net_wifi_set((const char *)&payload[2], ssid_len,
                 (const char *)&payload[2 + ssid_len], pass_len);
    send_ack(seq, UKHAS_ACK_OK);
}

static void ICACHE_FLASH_ATTR handle_mqtt_set(const uint8_t seq,
                                             const uint8_t *payload,
                                             uint8_t payload_len)
{
    if (payload_len < 6) {
        send_ack(seq, UKHAS_ACK_INVALID);
        return;
    }
    uint8_t host_len = payload[0];
    uint8_t user_len = payload[1];
    uint8_t pass_len = payload[2];
    uint8_t origin_len = payload[3];
    uint16_t port = ukhas_link_get_u16(&payload[4]);
    if (host_len > UKHAS_MQTT_HOST_MAX ||
        user_len > UKHAS_MQTT_USER_MAX ||
        pass_len > UKHAS_MQTT_PASS_MAX ||
        origin_len > UKHAS_MQTT_ORIGIN_MAX ||
        (uint16_t)payload_len !=
            (uint16_t)(6u + host_len + user_len + pass_len + origin_len)) {
        send_ack(seq, UKHAS_ACK_INVALID);
        return;
    }
    if (seq != 0 && seq == last_mqtt_seq) {
        send_ack(seq, UKHAS_ACK_OK);
        return;
    }
    last_mqtt_seq = seq;
    const uint8_t *p = &payload[6];
    const char *host = (const char *)p;
    p += host_len;
    const char *user = (const char *)p;
    p += user_len;
    const char *pass = (const char *)p;
    p += pass_len;
    const char *origin = (const char *)p;
    net_mqtt_set(host, host_len, port, user, user_len, pass, pass_len,
                 origin, origin_len);
    send_ack(seq, UKHAS_ACK_OK);
}

static void ICACHE_FLASH_ATTR handle_ntp_set(const uint8_t seq,
                                             const uint8_t *payload,
                                             uint8_t payload_len)
{
    if (payload_len < 1) {
        send_ack(seq, UKHAS_ACK_INVALID);
        return;
    }
    uint8_t host_len = payload[0];
    if (host_len == 0 || host_len > UKHAS_NTP_HOST_MAX ||
        (uint16_t)payload_len != (uint16_t)(1u + host_len)) {
        send_ack(seq, UKHAS_ACK_INVALID);
        return;
    }
    if (seq != 0 && seq == last_ntp_seq) {
        send_ack(seq, UKHAS_ACK_OK);
        return;
    }
    last_ntp_seq = seq;
    net_ntp_set((const char *)&payload[1], host_len);
    send_ack(seq, UKHAS_ACK_OK);
}

static void ICACHE_FLASH_ATTR handle_upload(const uint8_t seq,
                                            const uint8_t *payload,
                                            uint8_t payload_len)
{
    if (payload_len < 7) {
        send_upload_result(seq, UKHAS_UPLOAD_INVALID);
        return;
    }
    uint8_t data_len = payload[0];
    int16_t rssi = (int16_t)ukhas_link_get_u16(&payload[1]);
    uint32_t age = ukhas_link_get_u32(&payload[3]);
    if (data_len > UKHAS_UPLOAD_DATA_MAX ||
        (uint16_t)payload_len != (uint16_t)(7u + data_len)) {
        send_upload_result(seq, UKHAS_UPLOAD_INVALID);
        return;
    }
    net_upload(seq, &payload[7], data_len, rssi, age);
}

static void ICACHE_FLASH_ATTR handle_frame(const ukhas_link_frame_t *frame)
{
    if (ready_active) {
        ready_active = false;
        os_timer_disarm(&ready_timer);
    }

    if (frame->flags & UKHAS_LINK_FLAG_EVENT) {
        return;
    }
    if (frame->flags & UKHAS_LINK_FLAG_RESPONSE) {
        return;
    }

    switch (frame->type) {
    case UKHAS_MSG_PING:
        send_frame(UKHAS_MSG_PONG, frame->seq, UKHAS_LINK_FLAG_RESPONSE,
                   frame->payload, frame->payload_len);
        break;
    case UKHAS_MSG_WIFI_SET:
        handle_wifi_set(frame->seq, frame->payload, frame->payload_len);
        break;
    case UKHAS_MSG_MQTT_SET:
        handle_mqtt_set(frame->seq, frame->payload, frame->payload_len);
        break;
    case UKHAS_MSG_NTP_SET:
        handle_ntp_set(frame->seq, frame->payload, frame->payload_len);
        break;
    case UKHAS_MSG_UPLOAD:
        handle_upload(frame->seq, frame->payload, frame->payload_len);
        break;
    default:
        break;
    }
}

static void ICACHE_FLASH_ATTR rx_poll_timer_cb(void *arg)
{
    (void)arg;
    uint8_t count = (uint8_t)((READ_PERI_REG(UART_STATUS(0)) >> UART_RXFIFO_CNT_S) &
                              UART_RXFIFO_CNT);
    while (count-- > 0) {
        uint8_t byte = (uint8_t)(READ_PERI_REG(UART_FIFO(0)) & 0xFFu);
        int result = ukhas_link_decoder_feed(&rx_decoder, byte, &rx_frame);
        if (result == UKHAS_LINK_FEED_FRAME) {
            handle_frame(&rx_frame);
        }
    }
}

void ICACHE_FLASH_ATTR user_init(void)
{
    /* Keep SDK debug output off the framed protocol UART. */
    os_install_putc1(discard_putc);

    uart0_init();
    ukhas_link_decoder_init(&rx_decoder);
    net_init(send_frame);

    ready_active = true;
    send_ready();

    os_timer_disarm(&ready_timer);
    os_timer_setfn(&ready_timer, ready_timer_cb, NULL);
    os_timer_arm(&ready_timer, UKHAS_READY_INTERVAL_MS, 1);

    os_timer_disarm(&rx_poll_timer);
    os_timer_setfn(&rx_poll_timer, rx_poll_timer_cb, NULL);
    os_timer_arm(&rx_poll_timer, UKHAS_RX_POLL_MS, 1);
}

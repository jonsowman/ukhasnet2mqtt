#include "ch.h"
#include "hal.h"
#include "shell.h"
#include "chprintf.h"
#include "usb_cdc.h"
#include "link.h"
#include "link_protocol.h"
#include "config.h"
#include "rfm69.h"
#include "htu21.h"
#include "sensor.h"

#include <string.h>

#define SHELL_WA_SIZE   THD_WORKING_AREA_SIZE(1024)

static THD_WORKING_AREA(waUsbThread, 0x300);
static THD_WORKING_AREA(waRfmRxThread, 1024);

static volatile bool rfm_raw_mode;

static void esp_passthrough(BaseSequentialStream *chp, bool bootloader)
{
    SerialUSBDriver *sdu = usb_cdc_sdu();
    static SerialConfig sc = {
        115200,
        0,
        USART_CR2_STOP1_BITS | USART_CR2_LINEN,
        0
    };

    link_prepare_passthrough();

    palClearPad(GPIOF, GPIOF_ESP_RST);
    palClearPad(GPIOF, GPIOF_ESP_CHPD);
    palClearPad(GPIOA, GPIOA_ESP_GPIO15);
    if (bootloader) {
        palClearPad(GPIOA, GPIOA_ESP_GPIO0);
        chprintf(chp, "ESP entering bootloader...");
    } else {
        palSetPad(GPIOA, GPIOA_ESP_GPIO0);
        chprintf(chp, "ESP entering normal mode...");
    }

    chThdSleepMilliseconds(100);

    sdStart(&SD1, &sc);
    palSetPad(GPIOF, GPIOF_ESP_CHPD);
    palSetPad(GPIOF, GPIOF_ESP_RST);

    chThdSleepMilliseconds(500);
    chprintf(chp, "done!\r\n");

    while (true) {
        msg_t c;
        while ((c = chnGetTimeout(&SD1, TIME_IMMEDIATE)) != STM_TIMEOUT) {
            chSequentialStreamPut(chp, (uint8_t)c);
        }
        while ((c = chnGetTimeout((BaseChannel *)sdu, TIME_IMMEDIATE)) !=
               STM_TIMEOUT) {
            chSequentialStreamPut(&SD1, (uint8_t)c);
        }
        chThdSleepMilliseconds(1);
    }
}

static bool parse_u16(const char *s, uint16_t *out)
{
    unsigned long value = 0;
    if (s == NULL || *s == '\0') {
        return false;
    }
    while (*s) {
        if (*s < '0' || *s > '9') {
            return false;
        }
        value = value * 10u + (unsigned long)(*s - '0');
        if (value > 65535u) {
            return false;
        }
        s++;
    }
    if (value == 0) {
        return false;
    }
    *out = (uint16_t)value;
    return true;
}

static bool parse_u8_auto(const char *s, uint8_t *out)
{
    unsigned long value = 0;
    unsigned base = 10;
    if (s == NULL || *s == '\0') {
        return false;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
        if (*s == '\0') {
            return false;
        }
    }
    while (*s) {
        unsigned digit;
        if (*s >= '0' && *s <= '9') {
            digit = (unsigned)(*s - '0');
        } else if (base == 16 && *s >= 'a' && *s <= 'f') {
            digit = 10u + (unsigned)(*s - 'a');
        } else if (base == 16 && *s >= 'A' && *s <= 'F') {
            digit = 10u + (unsigned)(*s - 'A');
        } else {
            return false;
        }
        value = value * base + digit;
        if (value > 255u) {
            return false;
        }
        s++;
    }
    *out = (uint8_t)value;
    return true;
}

static void cmd_cfg(BaseSequentialStream *chp, int argc, char *argv[])
{
    const ukhas_config_t *cfg = config_get();

    if (argc == 1 && strcmp(argv[0], "show") == 0) {
        chprintf(chp,
                 "broker=%s:%u origin=%s user=%s pass=%s\r\n"
                 "wifi_ssid=%s wifi_pass=%s\r\n",
                 cfg->broker_host, cfg->broker_port, cfg->origin,
                 cfg->mqtt_user[0] ? cfg->mqtt_user : "-",
                 cfg->mqtt_pass[0] ? "(set)" : "(empty)",
                 cfg->wifi_ssid[0] ? cfg->wifi_ssid : "-",
                 cfg->wifi_pass[0] ? "(set)" : "(empty)");
        return;
    }

    if (argc == 3 && strcmp(argv[0], "broker") == 0) {
        uint16_t port;
        if (!parse_u16(argv[2], &port) ||
            !config_set_broker(argv[1], port)) {
            chprintf(chp, "error: invalid broker host/port\r\n");
            return;
        }
        link_notify_config_changed();
        chprintf(chp, "broker saved\r\n");
        return;
    }

    if (argc == 3 && strcmp(argv[0], "wifi") == 0) {
        if (!config_set_wifi(argv[1], argv[2])) {
            chprintf(chp, "error: invalid wifi ssid/password\r\n");
            return;
        }
        link_notify_config_changed();
        chprintf(chp, "wifi saved\r\n");
        return;
    }

    if (argc == 3 && strcmp(argv[0], "auth") == 0) {
        const char *user = strcmp(argv[1], "-") == 0 ? "" : argv[1];
        const char *pass = strcmp(argv[2], "-") == 0 ? "" : argv[2];
        if (!config_set_auth(user, pass)) {
            chprintf(chp, "error: invalid mqtt user/password\r\n");
            return;
        }
        link_notify_config_changed();
        chprintf(chp, "auth saved\r\n");
        return;
    }

    if (argc == 2 && strcmp(argv[0], "origin") == 0) {
        if (!config_set_origin(argv[1])) {
            chprintf(chp, "error: invalid origin\r\n");
            return;
        }
        link_notify_config_changed();
        chprintf(chp, "origin saved\r\n");
        return;
    }

    if (argc == 1 && strcmp(argv[0], "clear") == 0) {
        if (!config_clear()) {
            chprintf(chp, "error: could not clear config\r\n");
            return;
        }
        link_notify_config_changed();
        chprintf(chp, "config cleared\r\n");
        return;
    }

    chprintf(chp,
             "Usage: cfg show | clear | broker <host> <port> | "
             "wifi <ssid> <pass> | auth <user|-> <pass|-> | origin <name>\r\n");
}

static void cmd_rfm(BaseSequentialStream *chp, int argc, char *argv[])
{
    if (argc == 0 || (argc == 1 && strcmp(argv[0], "status") == 0)) {
        rfm69_status_t st;
        rfm69_get_status(&st);
        chprintf(chp,
                 "rfm init=%u present=%u version=0x%02x opmode=0x%02x "
                 "irq1=0x%02x irq2=0x%02x rssi_raw=%u rssi=%d init_count=%lu "
                 "init_failures=%lu resets=%lu rx_packets=%lu rx_crc_errors=%lu "
                 "rx_length_errors=%lu last_len=%u last_rssi=%d raw=%u\r\n",
                 st.initialized ? 1u : 0u,
                 st.present ? 1u : 0u,
                 st.version,
                 st.opmode,
                 st.irq_flags1,
                 st.irq_flags2,
                 st.rssi_raw,
                 st.rssi_dbm,
                 (unsigned long)st.init_count,
                 (unsigned long)st.init_failures,
                 (unsigned long)st.resets,
                 (unsigned long)st.rx_packets,
                 (unsigned long)st.rx_crc_errors,
                 (unsigned long)st.rx_length_errors,
                 st.last_packet_len,
                 st.last_rssi_dbm,
                 rfm_raw_mode ? 1u : 0u);
        return;
    }

    if (argc == 1 && strcmp(argv[0], "version") == 0) {
        uint8_t v = rfm69_read_reg(RFM69_REG_VERSION);
        chprintf(chp, "rfm version=0x%02x (%s)\r\n", v,
                 v == RFM69_VERSION_EXPECTED ? "OK" : "unexpected");
        return;
    }

    if (argc == 1 && strcmp(argv[0], "init") == 0) {
        bool ok = rfm69_init();
        chprintf(chp, "rfm init %s, version=0x%02x\r\n",
                 ok ? "ok" : "FAILED", rfm69_version());
        return;
    }

    if (argc == 1 && strcmp(argv[0], "reset") == 0) {
        rfm69_reset();
        chprintf(chp, "rfm reset (run 'rfm init' to reconfigure)\r\n");
        return;
    }

    if (argc >= 1 && argc <= 2 && strcmp(argv[0], "raw") == 0) {
        if (argc == 1) {
            chprintf(chp, "rfm raw mode %s\r\n",
                     rfm_raw_mode ? "on" : "off");
            return;
        }
        if (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0) {
            rfm_raw_mode = true;
            chprintf(chp, "rfm raw mode on\r\n");
            return;
        }
        if (strcmp(argv[1], "off") == 0 || strcmp(argv[1], "0") == 0) {
            rfm_raw_mode = false;
            chprintf(chp, "rfm raw mode off\r\n");
            return;
        }
        chprintf(chp, "Usage: rfm raw <on|off>\r\n");
        return;
    }

    if (argc >= 2 && argc <= 3 && strcmp(argv[0], "reg") == 0) {
        uint8_t reg;
        if (!parse_u8_auto(argv[1], &reg)) {
            chprintf(chp, "error: invalid register address\r\n");
            return;
        }
        if (argc == 2) {
            uint8_t val = rfm69_read_reg(reg);
            chprintf(chp, "rfm reg[0x%02x]=0x%02x\r\n", reg, val);
            return;
        }
        uint8_t val;
        if (!parse_u8_auto(argv[2], &val)) {
            chprintf(chp, "error: invalid register value\r\n");
            return;
        }
        uint8_t old = rfm69_read_reg(reg);
        rfm69_write_reg(reg, val);
        uint8_t now = rfm69_read_reg(reg);
        chprintf(chp, "rfm reg[0x%02x] 0x%02x -> 0x%02x\r\n", reg, old, now);
        return;
    }

    chprintf(chp,
             "Usage: rfm [status|version|init|reset|raw <on|off>|"
             "reg <addr> [value]]\r\n");
}

static void print_temp(BaseSequentialStream *chp, int16_t temp_x100)
{
    int32_t temp = temp_x100;
    const char *sign = "";
    if (temp < 0) {
        sign = "-";
        temp = -temp;
    }
    chprintf(chp, "%s%ld.%02ld", sign, (long)(temp / 100),
             (long)(temp % 100));
}

static void print_humidity(BaseSequentialStream *chp, uint16_t hum_x100)
{
    chprintf(chp, "%lu.%02lu", (unsigned long)(hum_x100 / 100),
             (unsigned long)(hum_x100 % 100));
}

static void cmd_htu(BaseSequentialStream *chp, int argc, char *argv[])
{
    if (argc == 0 || (argc == 1 && strcmp(argv[0], "status") == 0)) {
        htu21_status_t hs;
        sensor_status_t ss;
        htu21_get_status(&hs);
        sensor_get_status(&ss);
        chprintf(chp,
                 "htu init=%u present=%u last_ok=%u temp=",
                 hs.initialized ? 1u : 0u,
                 hs.present ? 1u : 0u,
                 hs.last_read_ok ? 1u : 0u);
        print_temp(chp, hs.temp_c_x100);
        chprintf(chp, " rh=");
        print_humidity(chp, hs.humidity_x100);
        chprintf(chp,
                 " raw_t=0x%04x raw_h=0x%04x tb=%02x,%02x,%02x "
                 "hb=%02x,%02x,%02x reg_ok=%u reg=0x%02x reads=%lu "
                 "errors=%lu last_error=%u seq=%c packets=%lu "
                 "send_failed=%lu interval=%lu\r\n",
                 hs.raw_temp,
                 hs.raw_humidity,
                 hs.temp_bytes[0], hs.temp_bytes[1], hs.temp_bytes[2],
                 hs.humidity_bytes[0], hs.humidity_bytes[1],
                 hs.humidity_bytes[2],
                 hs.user_reg_ok ? 1u : 0u,
                 hs.user_reg,
                 (unsigned long)hs.reads_ok,
                 (unsigned long)hs.reads_failed,
                 hs.last_error,
                 ss.next_sequence,
                 (unsigned long)ss.packets_queued,
                 (unsigned long)ss.packets_failed,
                 (unsigned long)SENSOR_INTERVAL_MS);
        return;
    }

    if (argc == 1 && strcmp(argv[0], "read") == 0) {
        int16_t temp_x100;
        uint16_t hum_x100;
        if (!htu21_read(&temp_x100, &hum_x100)) {
            htu21_status_t hs;
            htu21_get_status(&hs);
            chprintf(chp, "htu read FAILED (last_error=%u)\r\n",
                     hs.last_error);
            return;
        }
        chprintf(chp, "htu temp=");
        print_temp(chp, temp_x100);
        chprintf(chp, " rh=");
        print_humidity(chp, hum_x100);
        chprintf(chp, "\r\n");
        return;
    }

    if (argc == 1 && strcmp(argv[0], "send") == 0) {
        char packet[UKHAS_UPLOAD_DATA_MAX + 1];
        if (!sensor_send_now(packet, sizeof(packet))) {
            chprintf(chp, "htu send FAILED\r\n");
            return;
        }
        chprintf(chp, "htu packet queued: %s\r\n", packet);
        return;
    }

    if (argc == 1 && strcmp(argv[0], "init") == 0) {
        htu21_init();
        htu21_status_t hs;
        htu21_get_status(&hs);
        chprintf(chp, "htu init done, present=%u last_error=%u\r\n",
                 hs.present ? 1u : 0u, hs.last_error);
        return;
    }

    if (argc == 2 && strcmp(argv[0], "heater") == 0) {
        bool on;
        if (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0) {
            on = true;
        } else if (strcmp(argv[1], "off") == 0 ||
                   strcmp(argv[1], "0") == 0) {
            on = false;
        } else {
            chprintf(chp, "Usage: htu heater <on|off>\r\n");
            return;
        }
        if (!htu21_set_heater(on)) {
            chprintf(chp, "htu heater FAILED\r\n");
            return;
        }
        htu21_status_t hs;
        htu21_get_status(&hs);
        chprintf(chp, "htu heater %s, reg=0x%02x\r\n",
                 on ? "on" : "off", hs.user_reg);
        return;
    }

    chprintf(chp, "Usage: htu [status|read|send|init|heater <on|off>]\r\n");
}

static void cmd_esp(BaseSequentialStream *chp, int argc, char *argv[])
{
    if (argc == 2 && strcmp(argv[0], "pt") == 0) {
        if (strcmp(argv[1], "boot") == 0) {
            esp_passthrough(chp, true);
            return;
        }
        if (strcmp(argv[1], "norm") == 0) {
            esp_passthrough(chp, false);
            return;
        }
        chprintf(chp, "Usage: esp pt [boot|norm]\r\n");
        return;
    }

    if (argc == 0 || (argc == 1 && strcmp(argv[0], "status") == 0)) {
        link_status_t st;
        link_get_status(&st);
        chprintf(chp,
                 "esp ready=%u proto=%u fw=%u.%u.%u wifi=%u "
                 "ip=%u.%u.%u.%u mqtt=%u pings=%lu pongs=%lu "
                 "timeouts=%lu pong_errors=%lu ready_events=%lu rx_frames=%lu "
                 "rx_errors=%lu resets=%lu config_acks=%lu config_errors=%lu "
                 "uploads_sent=%lu uploads_ok=%lu uploads_failed=%lu "
                 "upload_timeouts=%lu uploads_queued=%lu uploads_dropped=%lu "
                 "last_pong_seq=%u last_pong_len=%u "
                 "last_upload_status=%u\r\n",
                 st.esp_ready ? 1u : 0u,
                 st.protocol_version,
                 st.fw_major, st.fw_minor, st.fw_patch,
                 st.wifi_state,
                 st.wifi_ip[0], st.wifi_ip[1], st.wifi_ip[2], st.wifi_ip[3],
                 st.mqtt_state,
                 (unsigned long)st.pings_sent,
                 (unsigned long)st.pongs_received,
                 (unsigned long)st.ping_timeouts,
                 (unsigned long)st.pong_errors,
                 (unsigned long)st.ready_events,
                 (unsigned long)st.rx_frames,
                 (unsigned long)st.rx_errors,
                 (unsigned long)st.resets,
                 (unsigned long)st.config_acks,
                 (unsigned long)st.config_errors,
                 (unsigned long)st.uploads_sent,
                 (unsigned long)st.uploads_ok,
                 (unsigned long)st.uploads_failed,
                 (unsigned long)st.upload_timeouts,
                 (unsigned long)st.uploads_queued,
                 (unsigned long)st.uploads_dropped,
                 st.last_pong_seq,
                 st.last_pong_len,
                 st.last_upload_status);
        return;
    }

    if (argc == 1 && strcmp(argv[0], "ping") == 0) {
        link_request_ping();
        chprintf(chp, "ping requested\r\n");
        return;
    }

    if (argc == 1 && strcmp(argv[0], "reset") == 0) {
        link_request_reset();
        chprintf(chp, "reset requested\r\n");
        return;
    }

    if (argc == 2 && strcmp(argv[0], "pub") == 0) {
        size_t len = strlen(argv[1]);
        if (len == 0 || len > UKHAS_UPLOAD_DATA_MAX) {
            chprintf(chp, "error: payload length must be 1..64\r\n");
            return;
        }
        if (!link_request_upload((const uint8_t *)argv[1], (uint8_t)len,
                                 0, 0)) {
            chprintf(chp, "error: upload request failed\r\n");
            return;
        }
        chprintf(chp, "upload requested\r\n");
        return;
    }

    chprintf(chp, "Usage: esp [status|ping|reset|pub <data>|pt boot|pt norm]\r\n");
}

static void cmd_dfu(BaseSequentialStream *chp, int argc, char *argv[])
{
    (void)argv;
    if (argc != 0) {
        chprintf(chp, "Usage: dfu\r\n");
        return;
    }
    chprintf(chp, "rebooting into USB DFU bootloader...\r\n");
    chThdSleepMilliseconds(100);
    ukhas_dfu_magic = UKHAS_DFU_MAGIC;
    NVIC_SystemReset();
    while (true) {
    }
}

static const ShellCommand shell_commands[] = {
    {"esp", cmd_esp},
    {"cfg", cmd_cfg},
    {"rfm", cmd_rfm},
    {"htu", cmd_htu},
    {"dfu", cmd_dfu},
    {NULL, NULL}
};

static ShellConfig shell_cfg = {
    NULL,
    shell_commands
};

static void rfm_print_raw_packet(const rfm69_packet_t *pkt)
{
    SerialUSBDriver *sdu = usb_cdc_sdu();
    if (sdu == NULL || sdu->config == NULL || sdu->config->usbp == NULL ||
        sdu->config->usbp->state != USB_ACTIVE) {
        return;
    }

    BaseSequentialStream *chp = (BaseSequentialStream *)sdu;
    chprintf(chp, "RFM RX len=%u rssi=%d crc=%u ascii=\"",
             pkt->len, pkt->rssi_dbm, pkt->crc_ok ? 1u : 0u);
    for (uint8_t i = 0; i < pkt->len; i++) {
        uint8_t c = pkt->data[i];
        chSequentialStreamPut(chp, (c >= 0x20u && c <= 0x7Eu) ? c : '.');
    }
    chprintf(chp, "\" hex=");
    for (uint8_t i = 0; i < pkt->len; i++) {
        chprintf(chp, "%02x", pkt->data[i]);
        if (i + 1 < pkt->len) {
            chprintf(chp, " ");
        }
    }
    chprintf(chp, "\r\n");
}

static THD_FUNCTION(rfm_rx_thread, arg)
{
    (void)arg;
    chRegSetThreadName("rfmrx");

    bool led_on = false;
    systime_t led_since = 0;
    while (true) {
        rfm69_packet_t pkt;
        if (rfm69_poll_packet(&pkt)) {
            if (rfm_raw_mode) {
                rfm_print_raw_packet(&pkt);
            }
            link_request_upload(pkt.data, pkt.len, pkt.rssi_dbm, 0);
            palSetPad(GPIOC, GPIOC_LED_868);
            led_since = chVTGetSystemTime();
            led_on = true;
        }
        if (led_on && chVTTimeElapsedSinceX(led_since) >= MS2ST(500)) {
            palClearPad(GPIOC, GPIOC_LED_868);
            led_on = false;
        }
        chThdSleepMilliseconds(10);
    }
}

static THD_FUNCTION(usb_thread, arg)
{
    (void)arg;
    chRegSetThreadName("usb");

    usb_cdc_start();
    shellInit();
    shell_cfg.sc_channel = (BaseSequentialStream *)usb_cdc_sdu();

    thread_t *shelltp = NULL;
    while (true) {
        if (shelltp == NULL &&
            usb_cdc_sdu()->config->usbp->state == USB_ACTIVE) {
            shelltp = shellCreate(&shell_cfg, SHELL_WA_SIZE, NORMALPRIO);
        } else if (shelltp != NULL && chThdTerminatedX(shelltp)) {
            chThdRelease(shelltp);
            shelltp = NULL;
        }
        chThdSleepMilliseconds(200);
    }
}

int main(void)
{
    halInit();
    chSysInit();

    config_init();
    htu21_init();
    rfm69_init();
    link_start();
    sensor_start();
    chThdCreateStatic(waRfmRxThread, sizeof(waRfmRxThread), NORMALPRIO,
                      rfm_rx_thread, NULL);
    chThdCreateStatic(waUsbThread, sizeof(waUsbThread), NORMALPRIO,
                      usb_thread, NULL);

    while (true) {
        chThdSleepMilliseconds(1000);
    }
}

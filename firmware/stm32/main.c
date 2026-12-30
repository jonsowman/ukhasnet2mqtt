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

extern volatile unsigned int ukhas_dfu_magic;

static THD_WORKING_AREA(waUsbThread, 0x300);
static THD_WORKING_AREA(waShellThread, 1280);
static THD_WORKING_AREA(waRfmRxThread, 1024);

static volatile bool rfm_raw_mode;
static volatile bool rfm_raw_only;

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
            streamPut(chp, (uint8_t)c);
        }
        while ((c = chnGetTimeout((BaseChannel *)sdu, TIME_IMMEDIATE)) !=
               STM_TIMEOUT) {
            streamPut(&SD1, (uint8_t)c);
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

static bool shell_confirm(BaseSequentialStream *chp, const char *prompt)
{
    chprintf(chp, "%s [y/N] ", prompt);
    bool first = true;
    bool at_start = true;
    bool yes = false;
    while (true) {
        uint8_t c = 0;
        size_t n = chnReadTimeout((BaseChannel *)chp, &c, 1, TIME_MS2I(15000));
        if (n == 0) {
            chprintf(chp, "\r\ntimeout, cancelled\r\n");
            return false;
        }
        if (c == '\n' && at_start) {
            continue; /* Ignore LF left over from a CRLF line ending. */
        }
        at_start = false;
        if (c == '\r' || c == '\n') {
            chprintf(chp, "\r\n");
            return yes;
        }
        if (c == 8 || c == 127 || c < 0x20) {
            continue;
        }
        chprintf(chp, "%c", c);
        if (first) {
            yes = (c == 'y' || c == 'Y');
            first = false;
        }
    }
}

static void cmd_cfg(BaseSequentialStream *chp, int argc, char *argv[])
{
    const ukhas_config_t *cfg = config_get();

    if (argc == 1 && strcmp(argv[0], "show") == 0) {
        chprintf(chp,
                 "broker=%s:%u origin=%s user=%s pass=%s\r\n"
                 "wifi_ssid=%s wifi_pass=%s ntp=%s\r\n"
                 "sensor=%s interval=%u\r\n",
                 cfg->broker_host, cfg->broker_port, cfg->origin,
                 cfg->mqtt_user[0] ? cfg->mqtt_user : "-",
                 cfg->mqtt_pass[0] ? "(set)" : "(empty)",
                 cfg->wifi_ssid[0] ? cfg->wifi_ssid : "-",
                 cfg->wifi_pass[0] ? "(set)" : "(empty)",
                 cfg->ntp_host[0] ? cfg->ntp_host : "-",
                 cfg->sensor_enabled ? "on" : "off",
                 cfg->sensor_interval_s);
        return;
    }

    if (argc == 3 && strcmp(argv[0], "broker") == 0) {
        uint16_t port;
        if (!parse_u16(argv[2], &port)) {
            chprintf(chp, "error: invalid broker host/port\r\n");
            return;
        }
        if (!shell_confirm(chp, "apply broker config?")) {
            chprintf(chp, "cancelled\r\n");
            return;
        }
        if (!config_set_broker(argv[1], port)) {
            chprintf(chp, "error: invalid broker host/port\r\n");
            return;
        }
        link_notify_config_changed(LINK_CONFIG_MQTT);
        chprintf(chp, "broker saved\r\n");
        return;
    }

    if (argc == 3 && strcmp(argv[0], "wifi") == 0) {
        if (!shell_confirm(chp, "apply wifi config?")) {
            chprintf(chp, "cancelled\r\n");
            return;
        }
        if (!config_set_wifi(argv[1], argv[2])) {
            chprintf(chp, "error: invalid wifi ssid/password\r\n");
            return;
        }
        link_notify_config_changed(LINK_CONFIG_WIFI);
        chprintf(chp, "wifi saved\r\n");
        return;
    }

    if (argc == 3 && strcmp(argv[0], "auth") == 0) {
        const char *user = strcmp(argv[1], "-") == 0 ? "" : argv[1];
        const char *pass = strcmp(argv[2], "-") == 0 ? "" : argv[2];
        if (!shell_confirm(chp, "apply MQTT auth config?")) {
            chprintf(chp, "cancelled\r\n");
            return;
        }
        if (!config_set_auth(user, pass)) {
            chprintf(chp, "error: invalid mqtt user/password\r\n");
            return;
        }
        link_notify_config_changed(LINK_CONFIG_MQTT);
        chprintf(chp, "auth saved\r\n");
        return;
    }

    if (argc == 2 && strcmp(argv[0], "origin") == 0) {
        if (!shell_confirm(chp, "apply gateway/node ID?")) {
            chprintf(chp, "cancelled\r\n");
            return;
        }
        if (!config_set_origin(argv[1])) {
            chprintf(chp, "error: invalid origin\r\n");
            return;
        }
        link_notify_config_changed(LINK_CONFIG_MQTT);
        chprintf(chp, "origin saved\r\n");
        return;
    }

    if (argc == 2 && strcmp(argv[0], "ntp") == 0) {
        if (!shell_confirm(chp, "apply NTP host?")) {
            chprintf(chp, "cancelled\r\n");
            return;
        }
        if (!config_set_ntp(argv[1])) {
            chprintf(chp, "error: invalid NTP host\r\n");
            return;
        }
        link_notify_config_changed(LINK_CONFIG_NTP);
        chprintf(chp, "ntp saved\r\n");
        return;
    }

    if (argc == 3 && strcmp(argv[0], "sensor") == 0) {
        bool enabled;
        if (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0) {
            enabled = true;
        } else if (strcmp(argv[1], "off") == 0 ||
                   strcmp(argv[1], "0") == 0) {
            enabled = false;
        } else {
            chprintf(chp, "Usage: cfg sensor <on|off> <interval_seconds>\r\n");
            return;
        }
        uint16_t interval;
        if (!parse_u16(argv[2], &interval)) {
            chprintf(chp, "error: invalid sensor interval\r\n");
            return;
        }
        if (!shell_confirm(chp, "apply sensor config?")) {
            chprintf(chp, "cancelled\r\n");
            return;
        }
        if (!config_set_sensor(enabled, interval)) {
            chprintf(chp, "error: invalid sensor interval\r\n");
            return;
        }
        chprintf(chp, "sensor saved\r\n");
        return;
    }

    if (argc == 1 && strcmp(argv[0], "clear") == 0) {
        if (!shell_confirm(chp, "clear all settings?")) {
            chprintf(chp, "cancelled\r\n");
            return;
        }
        if (!config_clear()) {
            chprintf(chp, "error: could not clear config\r\n");
            return;
        }
        link_notify_config_changed(LINK_CONFIG_ALL);
        chprintf(chp, "config cleared\r\n");
        return;
    }

    chprintf(chp,
             "Usage: cfg show | clear | broker <host> <port> | "
             "wifi <ssid> <pass> | auth <user|-> <pass|-> | origin <name> | "
             "ntp <host> | sensor <on|off> <interval_seconds>\r\n");
}

static void cmd_rfm(BaseSequentialStream *chp, int argc, char *argv[])
{
    if (argc == 0 || (argc == 1 && strcmp(argv[0], "status") == 0)) {
        rfm69_status_t st;
        rfm69_get_status(&st);
        uint8_t raw_state = !rfm_raw_mode ? 0u : (rfm_raw_only ? 2u : 1u);
        chprintf(chp,
                 "rfm init=%u present=%u version=0x%02x opmode=0x%02x "
                 "irq1=0x%02x irq2=0x%02x rssi_raw=%u rssi=%d init_count=%lu "
                 "init_failures=%lu resets=%lu rx_packets=%lu rx_crc_errors=%lu "
                 "rx_length_errors=%lu rx_fifo_overruns=%lu rx_recoveries=%lu "
                 "last_len=%u last_rssi=%d raw=%u\r\n",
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
                 (unsigned long)st.rx_fifo_overruns,
                 (unsigned long)st.rx_recoveries,
                 st.last_packet_len,
                 st.last_rssi_dbm,
                 raw_state);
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
                     !rfm_raw_mode ? "off" : (rfm_raw_only ? "only" : "on"));
            return;
        }
        if (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0) {
            rfm_raw_mode = true;
            rfm_raw_only = false;
            chprintf(chp, "rfm raw mode on\r\n");
            return;
        }
        if (strcmp(argv[1], "only") == 0) {
            rfm_raw_mode = true;
            rfm_raw_only = true;
            chprintf(chp, "rfm raw mode only\r\n");
            return;
        }
        if (strcmp(argv[1], "off") == 0 || strcmp(argv[1], "0") == 0) {
            rfm_raw_mode = false;
            rfm_raw_only = false;
            chprintf(chp, "rfm raw mode off\r\n");
            return;
        }
        chprintf(chp, "Usage: rfm raw <on|off|only>\r\n");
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
             "Usage: rfm [status|version|init|reset|raw <on|off|only>|"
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

static const char *htu_error_str(uint8_t err)
{
    switch (err) {
    case HTU21_OK:
        return "ok";
    case HTU21_ERR_BUS:
        return "bus";
    case HTU21_ERR_TIMEOUT:
        return "timeout";
    case HTU21_ERR_CRC:
        return "crc";
    case HTU21_ERR_DIAG_OPEN:
        return "diag open-circuit";
    case HTU21_ERR_DIAG_SHORT:
        return "diag short-circuit";
    default:
        return "unknown";
    }
}

static void cmd_htu(BaseSequentialStream *chp, int argc, char *argv[])
{
    if (argc == 0 || (argc == 1 && strcmp(argv[0], "status") == 0)) {
        htu21_status_t hs;
        sensor_status_t ss;
        const ukhas_config_t *cfg = config_get();
        htu21_get_status(&hs);
        sensor_get_status(&ss);
        chprintf(chp,
                 "htu init=%u present=%u last_ok=%u fault=%u temp=",
                 hs.initialized ? 1u : 0u,
                 hs.present ? 1u : 0u,
                 hs.last_read_ok ? 1u : 0u,
                 hs.diagnostic_fault ? 1u : 0u);
        print_temp(chp, hs.temp_c_x100);
        chprintf(chp, " rh=");
        print_humidity(chp, hs.humidity_x100);
        chprintf(chp,
                 " raw_t=0x%04x raw_h=0x%04x tb=%02x,%02x,%02x "
                 "hb=%02x,%02x,%02x reg_ok=%u reg=0x%02x reads=%lu "
                 "errors=%lu last_error=%u(%s) seq=%c packets=%lu "
                 "send_failed=%lu sensor=%s interval=%u\r\n",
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
                 htu_error_str(hs.last_error),
                 ss.next_sequence,
                 (unsigned long)ss.packets_queued,
                 (unsigned long)ss.packets_failed,
                 cfg->sensor_enabled ? "on" : "off",
                 cfg->sensor_interval_s);
        return;
    }

    if (argc == 1 && strcmp(argv[0], "read") == 0) {
        int16_t temp_x100;
        uint16_t hum_x100;
        if (!htu21_read(&temp_x100, &hum_x100)) {
            htu21_status_t hs;
            htu21_get_status(&hs);
            chprintf(chp, "htu read FAILED (last_error=%u: %s)\r\n",
                     hs.last_error, htu_error_str(hs.last_error));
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
                 "ip=%u.%u.%u.%u mqtt=%u time_sync=%u epoch=%lu "
                 "free_heap=%lu mqtt_reconnects=%lu mqtt_disconnects=%lu "
                 "pings=%lu pongs=%lu "
                 "timeouts=%lu pong_errors=%lu ready_events=%lu rx_frames=%lu "
                 "rx_errors=%lu resets=%lu config_acks=%lu config_errors=%lu "
                 "uploads_sent=%lu uploads_ok=%lu uploads_failed=%lu "
                 "upload_timeouts=%lu uploads_queued=%lu uploads_dropped=%lu "
                 "uploads_retried=%lu esp_watchdog_resets=%lu "
                 "last_pong_seq=%u last_pong_len=%u "
                 "last_upload_status=%u\r\n",
                 st.esp_ready ? 1u : 0u,
                 st.protocol_version,
                 st.fw_major, st.fw_minor, st.fw_patch,
                 st.wifi_state,
                 st.wifi_ip[0], st.wifi_ip[1], st.wifi_ip[2], st.wifi_ip[3],
                 st.mqtt_state,
                 st.time_synced ? 1u : 0u,
                 (unsigned long)st.time_epoch,
                 (unsigned long)st.esp_free_heap,
                 (unsigned long)st.mqtt_reconnects,
                 (unsigned long)st.mqtt_disconnects,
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
                 (unsigned long)st.uploads_retried,
                 (unsigned long)st.esp_watchdog_resets,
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

static void cmd_reboot(BaseSequentialStream *chp, int argc, char *argv[])
{
    (void)argv;
    if (argc != 0) {
        chprintf(chp, "Usage: reboot\r\n");
        return;
    }
    chprintf(chp, "rebooting...\r\n");
    chThdSleepMilliseconds(100);
    NVIC_SystemReset();
    while (true) {
    }
}

static void cmd_status(BaseSequentialStream *chp, int argc, char *argv[])
{
    (void)argv;
    if (argc != 0) {
        chprintf(chp, "Usage: status\r\n");
        return;
    }
    link_status_t st;
    rfm69_status_t rs;
    htu21_status_t hs;
    sensor_status_t ss;
    const ukhas_config_t *cfg = config_get();
    link_get_status(&st);
    rfm69_get_status(&rs);
    htu21_get_status(&hs);
    sensor_get_status(&ss);
    uint32_t uptime_s =
        (uint32_t)(chVTGetSystemTimeX() / CH_CFG_ST_FREQUENCY);

    chprintf(chp, "status uptime=%lus fw=%u.%u.%u origin=%s\r\n",
             (unsigned long)uptime_s,
             st.fw_major, st.fw_minor, st.fw_patch, cfg->origin);
    chprintf(chp,
             " esp ready=%u wifi=%u mqtt=%u time_sync=%u epoch=%lu "
             "free_heap=%lu reconnects=%lu disconnects=%lu\r\n",
             st.esp_ready ? 1u : 0u, st.wifi_state, st.mqtt_state,
             st.time_synced ? 1u : 0u, (unsigned long)st.time_epoch,
             (unsigned long)st.esp_free_heap,
             (unsigned long)st.mqtt_reconnects,
             (unsigned long)st.mqtt_disconnects);
    chprintf(chp,
             " uploads sent=%lu ok=%lu failed=%lu timeouts=%lu queued=%lu "
             "dropped=%lu retried=%lu esp_resets=%lu\r\n",
             (unsigned long)st.uploads_sent, (unsigned long)st.uploads_ok,
             (unsigned long)st.uploads_failed,
             (unsigned long)st.upload_timeouts,
             (unsigned long)st.uploads_queued,
             (unsigned long)st.uploads_dropped,
             (unsigned long)st.uploads_retried,
             (unsigned long)st.esp_watchdog_resets);
    uint8_t raw_state = !rfm_raw_mode ? 0u : (rfm_raw_only ? 2u : 1u);
    chprintf(chp,
             " rfm present=%u rx_packets=%lu crc_errors=%lu "
             "fifo_overruns=%lu recoveries=%lu raw=%u\r\n",
             rs.present ? 1u : 0u,
             (unsigned long)rs.rx_packets,
             (unsigned long)rs.rx_crc_errors,
             (unsigned long)rs.rx_fifo_overruns,
             (unsigned long)rs.rx_recoveries, raw_state);
    chprintf(chp,
             " htu present=%u fault=%u last_ok=%u temp=",
             hs.present ? 1u : 0u, hs.diagnostic_fault ? 1u : 0u,
             hs.last_read_ok ? 1u : 0u);
    print_temp(chp, hs.temp_c_x100);
    chprintf(chp, " rh=");
    print_humidity(chp, hs.humidity_x100);
    chprintf(chp,
             " errors=%lu last_error=%u(%s) sensor=%s interval=%u "
             "packets=%lu send_failed=%lu\r\n",
             (unsigned long)hs.reads_failed, hs.last_error,
             htu_error_str(hs.last_error),
             cfg->sensor_enabled ? "on" : "off",
             cfg->sensor_interval_s,
             (unsigned long)ss.packets_queued,
             (unsigned long)ss.packets_failed);
}

static const ShellCommand shell_commands[] = {
    {"status", cmd_status},
    {"reboot", cmd_reboot},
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
        streamPut(chp, (c >= 0x20u && c <= 0x7Eu) ? c : '.');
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
    systime_t last_health = chVTGetSystemTime();
    while (true) {
        rfm69_packet_t pkt;
        if (rfm69_poll_packet(&pkt)) {
            if (rfm_raw_mode) {
                rfm_print_raw_packet(&pkt);
            }
            if (!rfm_raw_only) {
                link_request_upload(pkt.data, pkt.len, pkt.rssi_dbm, 0);
            }
            palSetPad(GPIOC, GPIOC_LED_868);
            led_since = chVTGetSystemTime();
            led_on = true;
        }
        if (chVTTimeElapsedSinceX(last_health) >= TIME_MS2I(5000)) {
            last_health = chVTGetSystemTime();
            (void)rfm69_health_check();
        }
        if (led_on && chVTTimeElapsedSinceX(led_since) >= TIME_MS2I(500)) {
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
            shell_cfg.sc_channel = (BaseSequentialStream *)usb_cdc_sdu();
            shelltp = chThdCreateStatic(waShellThread, sizeof(waShellThread),
                                        NORMALPRIO, shellThread,
                                        &shell_cfg);
        } else if (shelltp != NULL && chThdTerminatedX(shelltp)) {
            chThdRelease(shelltp);
            shelltp = NULL;
        }
        chThdSleepMilliseconds(200);
    }
}

static void iwdg_init(void)
{
    RCC->CSR |= RCC_CSR_LSION;
    while ((RCC->CSR & RCC_CSR_LSIRDY) == 0u) {
    }
    IWDG->KR = 0xCCCCu;
    IWDG->KR = 0x5555u;
    IWDG->PR = 0x04u;     /* LSI / 64 */
    IWDG->RLR = 2499u;    /* ~4 seconds timeout */
    while (IWDG->SR & (IWDG_SR_PVU | IWDG_SR_RVU)) {
    }
    IWDG->KR = 0xAAAAu;
}

static void iwdg_feed(void)
{
    IWDG->KR = 0xAAAAu;
}

static void update_status_leds(uint32_t tick)
{
    link_status_t st;
    htu21_status_t hs;
    link_get_status(&st);
    htu21_get_status(&hs);

    /* PC15 green: solid on got-IP, blink while connecting, off otherwise. */
    if (st.wifi_state == UKHAS_WIFI_GOT_IP) {
        palSetPad(GPIOC, GPIOC_LED_WIFI);
    } else if (st.wifi_state == UKHAS_WIFI_CONNECTING) {
        if ((tick / 3u) & 1u) {
            palSetPad(GPIOC, GPIOC_LED_WIFI);
        } else {
            palClearPad(GPIOC, GPIOC_LED_WIFI);
        }
    } else {
        palClearPad(GPIOC, GPIOC_LED_WIFI);
    }

    /* PC13 aux: fast blink no MQTT, slow blink no time, double-blink sensor
     * fault, solid when everything is healthy. */
    bool aux = false;
    if (!st.esp_ready || st.mqtt_state != UKHAS_MQTT_CONNECTED) {
        aux = ((tick / 3u) & 1u) != 0u;
    } else if (!st.time_synced) {
        aux = ((tick / 10u) & 1u) != 0u;
    } else if (hs.diagnostic_fault) {
        uint32_t phase = tick % 20u;
        aux = (phase == 0u || phase == 2u);
    } else {
        aux = true;
    }
    if (aux) {
        palSetPad(GPIOC, GPIOC_LED_AUX);
    } else {
        palClearPad(GPIOC, GPIOC_LED_AUX);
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

    iwdg_init();
    uint32_t led_tick = 0;
    while (true) {
        iwdg_feed();
        update_status_leds(led_tick++);
        chThdSleepMilliseconds(100);
    }
}

#ifndef UKHAS_STM32_LINK_H
#define UKHAS_STM32_LINK_H

#include <stdbool.h>
#include <stdint.h>

#define LINK_CONFIG_WIFI  0x01u
#define LINK_CONFIG_MQTT  0x02u
#define LINK_CONFIG_NTP   0x04u
#define LINK_CONFIG_ALL   (LINK_CONFIG_WIFI | LINK_CONFIG_MQTT | LINK_CONFIG_NTP)

typedef struct {
    bool esp_ready;
    uint8_t protocol_version;
    uint8_t fw_major;
    uint8_t fw_minor;
    uint8_t fw_patch;

    uint8_t wifi_state;
    uint8_t wifi_ip[4];
    uint8_t mqtt_state;
    bool time_synced;
    uint32_t time_epoch;
    uint32_t esp_free_heap;
    uint32_t mqtt_reconnects;
    uint32_t mqtt_disconnects;

    uint32_t pings_sent;
    uint32_t pongs_received;
    uint32_t ping_timeouts;
    uint32_t pong_errors;
    uint32_t ready_events;
    uint32_t rx_frames;
    uint32_t rx_errors;
    uint32_t resets;
    uint32_t config_acks;
    uint32_t config_errors;
    uint32_t uploads_sent;
    uint32_t uploads_ok;
    uint32_t uploads_failed;
    uint32_t upload_timeouts;
    uint32_t uploads_queued;
    uint32_t uploads_dropped;
    uint32_t uploads_retried;
    uint32_t esp_watchdog_resets;
    uint8_t last_pong_seq;
    uint8_t last_pong_len;
    uint8_t last_upload_status;
} link_status_t;

void link_start(void);
void link_request_ping(void);
void link_request_reset(void);
void link_notify_config_changed(uint8_t sections);
bool link_request_upload(const uint8_t *data, uint8_t len, int16_t rssi, uint32_t age_ms);
void link_get_status(link_status_t *out);
void link_prepare_passthrough(void);

#endif /* UKHAS_STM32_LINK_H */

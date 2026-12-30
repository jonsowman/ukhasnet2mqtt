#include "ch.h"
#include "hal.h"
#include "link.h"
#include "link_protocol.h"
#include "config.h"

#include <string.h>

#define ESP_UART_BAUD             115200
#define PING_INTERVAL_MS          500
#define REQUEST_TIMEOUT_MS        500
#define UPLOAD_TIMEOUT_MS         5000
#define CONFIG_RETRIES_MAX        2
#define ESP_READY_TIMEOUT_MS      5000
#define ESP_FAIL_RESET_THRESHOLD  10
#define UPLOAD_QUEUE_LEN          4
#define UPLOAD_RETRIES_MAX        1

static THD_WORKING_AREA(waLinkThread, 1024);

static mutex_t state_mutex;

static SerialConfig esp_serial_cfg = {
    ESP_UART_BAUD,
    0,
    USART_CR2_STOP1_BITS | USART_CR2_LINEN,
    0
};

static bool serial_started;
static ukhas_link_decoder_t decoder;
static ukhas_link_frame_t rx_frame;
static ukhas_link_frame_t tx_frame;
static uint8_t tx_wire[UKHAS_LINK_MAX_WIRE];

typedef enum {
    PENDING_NONE = 0,
    PENDING_PING,
    PENDING_WIFI_SET,
    PENDING_MQTT_SET,
    PENDING_NTP_SET,
    PENDING_UPLOAD,
} pending_kind_t;

static bool esp_ready;
static uint8_t protocol_version;
static uint8_t fw_major;
static uint8_t fw_minor;
static uint8_t fw_patch;
static uint8_t wifi_state;
static uint8_t wifi_ip[4];
static uint8_t mqtt_state;
static bool time_synced;
static uint32_t time_epoch;
static uint32_t esp_free_heap;
static uint32_t mqtt_reconnects;
static uint32_t mqtt_disconnects;
static uint8_t link_fail_streak;

static uint8_t next_seq = 1;
static pending_kind_t pending_kind;
static uint8_t pending_seq;
static uint8_t pending_retries;
static systime_t pending_since;
static systime_t last_ping_time;
static systime_t reset_time;

static bool ping_requested;
static bool reset_requested;
static volatile bool passthrough_requested;
static volatile bool passthrough_active;

static bool config_dirty;
static uint8_t config_stage;

typedef struct {
    uint8_t data[UKHAS_UPLOAD_DATA_MAX];
    uint8_t len;
    int16_t rssi;
    uint32_t age_ms;
    uint8_t retries;
    systime_t queued_at;
} upload_item_t;

static upload_item_t upload_queue[UPLOAD_QUEUE_LEN];
static uint8_t upload_head;
static uint8_t upload_tail;
static uint8_t upload_count;
static upload_item_t pending_upload_item;

static uint32_t pings_sent;
static uint32_t pongs_received;
static uint32_t ping_timeouts;
static uint32_t pong_errors;
static uint32_t ready_events;
static uint32_t rx_frames;
static uint32_t rx_errors;
static uint32_t resets;
static uint32_t config_acks;
static uint32_t config_errors;
static uint32_t uploads_sent;
static uint32_t uploads_ok;
static uint32_t uploads_failed;
static uint32_t upload_timeouts;
static uint32_t uploads_dropped;
static uint32_t uploads_retried;
static uint32_t esp_watchdog_resets;
static uint8_t last_pong_seq;
static uint8_t last_pong_len;
static uint8_t last_upload_status;

static const uint8_t ping_payload[4] = {'S', 'T', 'M', '3'};

static void state_lock(void)
{
    chMtxLock(&state_mutex);
}

static void state_unlock(void)
{
    chMtxUnlock(&state_mutex);
}

static uint8_t next_sequence(void)
{
    uint8_t seq = next_seq++;
    if (next_seq == 0) {
        next_seq = 1;
    }
    return seq;
}

static void esp_reset(void)
{
    if (serial_started) {
        sdStop(&SD1);
        serial_started = false;
    }

    palClearPad(GPIOF, GPIOF_ESP_RST);
    palClearPad(GPIOF, GPIOF_ESP_CHPD);
    palSetPad(GPIOA, GPIOA_ESP_GPIO0);
    palClearPad(GPIOA, GPIOA_ESP_GPIO15);

    chThdSleepMilliseconds(100);

    sdStart(&SD1, &esp_serial_cfg);
    serial_started = true;
    ukhas_link_decoder_init(&decoder);

    palSetPad(GPIOF, GPIOF_ESP_CHPD);
    palSetPad(GPIOF, GPIOF_ESP_RST);

    state_lock();
    reset_time = chVTGetSystemTime();
    esp_ready = false;
    pending_kind = PENDING_NONE;
    pending_retries = 0;
    config_dirty = false;
    config_stage = 0;
    wifi_state = UKHAS_WIFI_IDLE;
    mqtt_state = UKHAS_MQTT_IDLE;
    time_synced = false;
    time_epoch = 0;
    esp_free_heap = 0;
    link_fail_streak = 0;
    memset(wifi_ip, 0, sizeof(wifi_ip));
    resets++;
    state_unlock();
}

static void send_frame(uint8_t type, uint8_t seq, uint8_t flags,
                       const uint8_t *payload, uint8_t payload_len)
{
    if (!serial_started) {
        return;
    }

    tx_frame.type = type;
    tx_frame.seq = seq;
    tx_frame.flags = flags;
    tx_frame.payload_len = payload_len;
    if (payload_len > 0) {
        memcpy(tx_frame.payload, payload, payload_len);
    }

    size_t wire_len = ukhas_link_encode(&tx_frame, tx_wire, sizeof(tx_wire));
    if (wire_len > 0) {
        sdWrite(&SD1, tx_wire, wire_len);
    }
}

static void send_config_wifi(uint8_t seq)
{
    const ukhas_config_t *cfg = config_get();
    size_t ssid_len = strlen(cfg->wifi_ssid);
    size_t pass_len = strlen(cfg->wifi_pass);
    if (ssid_len > UKHAS_WIFI_SSID_MAX || pass_len > UKHAS_WIFI_PASS_MAX) {
        return;
    }

    uint8_t payload[2 + UKHAS_WIFI_SSID_MAX + UKHAS_WIFI_PASS_MAX];
    payload[0] = (uint8_t)ssid_len;
    payload[1] = (uint8_t)pass_len;
    memcpy(&payload[2], cfg->wifi_ssid, ssid_len);
    memcpy(&payload[2 + ssid_len], cfg->wifi_pass, pass_len);
    send_frame(UKHAS_MSG_WIFI_SET, seq, 0, payload,
               (uint8_t)(2 + ssid_len + pass_len));
}

static void send_config_mqtt(uint8_t seq)
{
    const ukhas_config_t *cfg = config_get();
    size_t host_len = strlen(cfg->broker_host);
    size_t user_len = strlen(cfg->mqtt_user);
    size_t pass_len = strlen(cfg->mqtt_pass);
    size_t origin_len = strlen(cfg->origin);
    if (host_len > UKHAS_MQTT_HOST_MAX ||
        user_len > UKHAS_MQTT_USER_MAX ||
        pass_len > UKHAS_MQTT_PASS_MAX ||
        origin_len > UKHAS_MQTT_ORIGIN_MAX) {
        return;
    }

    uint8_t payload[6 + UKHAS_MQTT_HOST_MAX + UKHAS_MQTT_USER_MAX +
                    UKHAS_MQTT_PASS_MAX + UKHAS_MQTT_ORIGIN_MAX];
    payload[0] = (uint8_t)host_len;
    payload[1] = (uint8_t)user_len;
    payload[2] = (uint8_t)pass_len;
    payload[3] = (uint8_t)origin_len;
    ukhas_link_put_u16(&payload[4], cfg->broker_port);
    size_t off = 6;
    memcpy(&payload[off], cfg->broker_host, host_len);
    off += host_len;
    memcpy(&payload[off], cfg->mqtt_user, user_len);
    off += user_len;
    memcpy(&payload[off], cfg->mqtt_pass, pass_len);
    off += pass_len;
    memcpy(&payload[off], cfg->origin, origin_len);
    off += origin_len;

    send_frame(UKHAS_MSG_MQTT_SET, seq, 0, payload, (uint8_t)off);
}

static void send_config_ntp(uint8_t seq)
{
    const ukhas_config_t *cfg = config_get();
    size_t host_len = strlen(cfg->ntp_host);
    if (host_len == 0 || host_len > UKHAS_NTP_HOST_MAX) {
        return;
    }
    uint8_t payload[1 + UKHAS_NTP_HOST_MAX];
    payload[0] = (uint8_t)host_len;
    memcpy(&payload[1], cfg->ntp_host, host_len);
    send_frame(UKHAS_MSG_NTP_SET, seq, 0, payload, (uint8_t)(1 + host_len));
}

static void send_upload_now(uint8_t seq, const uint8_t *data, uint8_t len,
                            int16_t rssi, uint32_t age_ms)
{
    uint8_t payload[7 + UKHAS_UPLOAD_DATA_MAX];
    payload[0] = len;
    ukhas_link_put_u16(&payload[1], (uint16_t)rssi);
    ukhas_link_put_u32(&payload[3], age_ms);
    if (len > 0) {
        memcpy(&payload[7], data, len);
    }
    send_frame(UKHAS_MSG_UPLOAD, seq, 0, payload, (uint8_t)(7 + len));
}

static void handle_config_ack(uint8_t seq, const uint8_t *payload, uint8_t len)
{
    bool valid = false;

    state_lock();
    if (pending_kind == PENDING_WIFI_SET && seq == pending_seq) {
        valid = (len >= 1 && payload[0] == UKHAS_ACK_OK);
        pending_kind = PENDING_NONE;
        pending_retries = 0;
        if (valid) {
            config_stage = 1;
            config_acks++;
        } else {
            config_errors++;
            config_dirty = true;
            config_stage = 0;
        }
    } else if (pending_kind == PENDING_MQTT_SET && seq == pending_seq) {
        valid = (len >= 1 && payload[0] == UKHAS_ACK_OK);
        pending_kind = PENDING_NONE;
        pending_retries = 0;
        if (valid) {
            config_stage = 2;
            config_acks++;
        } else {
            config_errors++;
            config_dirty = true;
            config_stage = 0;
        }
    } else if (pending_kind == PENDING_NTP_SET && seq == pending_seq) {
        valid = (len >= 1 && payload[0] == UKHAS_ACK_OK);
        pending_kind = PENDING_NONE;
        pending_retries = 0;
        if (valid) {
            config_dirty = false;
            config_stage = 0;
            config_acks++;
        } else {
            config_errors++;
            config_dirty = true;
            config_stage = 0;
        }
    }
    state_unlock();
}

static void handle_frame(const ukhas_link_frame_t *frame)
{
    if (frame->flags & UKHAS_LINK_FLAG_EVENT) {
        if (frame->type == UKHAS_MSG_READY &&
            frame->payload_len == sizeof(ukhas_link_ready_payload_t)) {
            ukhas_link_ready_payload_t ready;
            memcpy(&ready, frame->payload, sizeof(ready));

            state_lock();
            rx_frames++;
            protocol_version = ready.protocol_version;
            fw_major = ready.fw_major;
            fw_minor = ready.fw_minor;
            fw_patch = ready.fw_patch;
            ready_events++;
            if (!esp_ready) {
                esp_ready = true;
                config_dirty = true;
                config_stage = 0;
                pending_kind = PENDING_NONE;
                pending_retries = 0;
                last_ping_time = chVTGetSystemTime();
            }
            state_unlock();
        } else if (frame->type == UKHAS_MSG_WIFI_STATE && frame->payload_len >= 5) {
            state_lock();
            rx_frames++;
            wifi_state = frame->payload[0];
            memcpy(wifi_ip, &frame->payload[1], 4);
            state_unlock();
        } else if (frame->type == UKHAS_MSG_MQTT_STATE && frame->payload_len >= 1) {
            state_lock();
            rx_frames++;
            mqtt_state = frame->payload[0];
            state_unlock();
        } else if (frame->type == UKHAS_MSG_NET_STATUS &&
                   frame->payload_len >= UKHAS_NET_STATUS_PAYLOAD_LEN) {
            state_lock();
            rx_frames++;
            time_synced = frame->payload[0] != 0;
            time_epoch = ukhas_link_get_u32(&frame->payload[1]);
            esp_free_heap = ukhas_link_get_u32(&frame->payload[5]);
            mqtt_reconnects = ukhas_link_get_u32(&frame->payload[9]);
            mqtt_disconnects = ukhas_link_get_u32(&frame->payload[13]);
            state_unlock();
        }
        return;
    }

    if (!(frame->flags & UKHAS_LINK_FLAG_RESPONSE)) {
        return;
    }

    if (frame->type == UKHAS_MSG_PONG) {
        bool valid = false;
        state_lock();
        rx_frames++;
        if (pending_kind == PENDING_PING && frame->seq == pending_seq) {
            valid = (frame->payload_len == sizeof(ping_payload) &&
                     memcmp(frame->payload, ping_payload, sizeof(ping_payload)) == 0);
            pending_kind = PENDING_NONE;
            if (valid) {
                pongs_received++;
                last_pong_seq = frame->seq;
                last_pong_len = frame->payload_len;
                link_fail_streak = 0;
            } else {
                pong_errors++;
            }
        }
        state_unlock();
    } else if (frame->type == UKHAS_MSG_ACK) {
        state_lock();
        rx_frames++;
        link_fail_streak = 0;
        state_unlock();
        handle_config_ack(frame->seq, frame->payload, frame->payload_len);
    } else if (frame->type == UKHAS_MSG_UPLOAD_RESULT &&
               frame->payload_len >= 1) {
        state_lock();
        rx_frames++;
        link_fail_streak = 0;
        if (pending_kind == PENDING_UPLOAD && frame->seq == pending_seq) {
            last_upload_status = frame->payload[0];
            systime_t now = chVTGetSystemTime();
            if (last_upload_status == UKHAS_UPLOAD_OK) {
                uploads_ok++;
            } else {
                uploads_failed++;
                if (last_upload_status != UKHAS_UPLOAD_INVALID &&
                    pending_upload_item.retries < UPLOAD_RETRIES_MAX) {
                    if (upload_count < UPLOAD_QUEUE_LEN) {
                        pending_upload_item.retries++;
                        pending_upload_item.queued_at = now;
                        upload_queue[upload_tail] = pending_upload_item;
                        upload_tail =
                            (uint8_t)((upload_tail + 1u) % UPLOAD_QUEUE_LEN);
                        upload_count++;
                        uploads_retried++;
                    } else {
                        uploads_dropped++;
                    }
                }
            }
            pending_kind = PENDING_NONE;
        }
        state_unlock();
    }
}

static THD_FUNCTION(link_thread, arg)
{
    (void)arg;
    chRegSetThreadName("link");
    ukhas_link_decoder_init(&decoder);

    esp_reset();

    while (true) {
        if (passthrough_requested) {
            if (serial_started) {
                sdStop(&SD1);
                serial_started = false;
            }
            passthrough_active = true;
            while (true) {
                chThdSleepMilliseconds(1000);
            }
        }

        msg_t c;
        while (serial_started &&
               (c = sdGetTimeout(&SD1, TIME_IMMEDIATE)) != STM_TIMEOUT) {
            int result = ukhas_link_decoder_feed(&decoder, (uint8_t)c, &rx_frame);
            if (result == UKHAS_LINK_FEED_FRAME) {
                handle_frame(&rx_frame);
            } else if (result == UKHAS_LINK_FEED_ERROR) {
                state_lock();
                rx_errors++;
                state_unlock();
            }
        }

        bool do_reset = false;
        bool resend_config = false;
        pending_kind_t resend_kind = PENDING_NONE;
        uint8_t resend_seq = 0;

        uint8_t cfg_seq = 0;
        uint8_t up_seq = 0;
        uint8_t local_upload[UKHAS_UPLOAD_DATA_MAX];
        uint8_t local_upload_len = 0;
        int16_t local_upload_rssi = 0;
        uint32_t local_upload_age_ms = 0;
        bool do_ping_now = false;
        bool do_config_wifi = false;
        bool do_config_mqtt = false;
        bool do_config_ntp = false;

        systime_t now = chVTGetSystemTime();

        state_lock();
        if (reset_requested) {
            reset_requested = false;
            do_reset = true;
        }
        if (ping_requested) {
            ping_requested = false;
            if (pending_kind == PENDING_NONE) {
                do_ping_now = true;
            }
        }

        if (pending_kind != PENDING_NONE) {
            uint32_t timeout_ms = (pending_kind == PENDING_UPLOAD) ?
                                  UPLOAD_TIMEOUT_MS : REQUEST_TIMEOUT_MS;
            if (chVTTimeElapsedSinceX(pending_since) >= MS2ST(timeout_ms)) {
                if (pending_kind == PENDING_WIFI_SET ||
                    pending_kind == PENDING_MQTT_SET ||
                    pending_kind == PENDING_NTP_SET) {
                    if (pending_retries < CONFIG_RETRIES_MAX) {
                        pending_retries++;
                        pending_since = now;
                        resend_config = true;
                        resend_kind = pending_kind;
                        resend_seq = pending_seq;
                    } else {
                        config_errors++;
                        pending_kind = PENDING_NONE;
                        pending_retries = 0;
                        config_dirty = true;
                        config_stage = 0;
                        do_reset = true;
                    }
                } else if (pending_kind == PENDING_PING) {
                    ping_timeouts++;
                    pending_kind = PENDING_NONE;
                    if (link_fail_streak < 255u) {
                        link_fail_streak++;
                    }
                    if (link_fail_streak >= ESP_FAIL_RESET_THRESHOLD) {
                        link_fail_streak = 0;
                        esp_watchdog_resets++;
                        do_reset = true;
                    }
                } else if (pending_kind == PENDING_UPLOAD) {
                    upload_timeouts++;
                    pending_kind = PENDING_NONE;
                    if (pending_upload_item.retries < UPLOAD_RETRIES_MAX) {
                        if (upload_count < UPLOAD_QUEUE_LEN) {
                            pending_upload_item.retries++;
                            pending_upload_item.age_ms += UPLOAD_TIMEOUT_MS;
                            pending_upload_item.queued_at = now;
                            upload_queue[upload_tail] = pending_upload_item;
                            upload_tail = (uint8_t)((upload_tail + 1u) %
                                                    UPLOAD_QUEUE_LEN);
                            upload_count++;
                            uploads_retried++;
                        } else {
                            uploads_dropped++;
                        }
                    }
                    if (link_fail_streak < 255u) {
                        link_fail_streak++;
                    }
                    if (link_fail_streak >= ESP_FAIL_RESET_THRESHOLD) {
                        link_fail_streak = 0;
                        esp_watchdog_resets++;
                        do_reset = true;
                    }
                }
            }
        }

        if (!do_reset && esp_ready && pending_kind == PENDING_NONE) {
            if (config_dirty) {
                uint8_t seq = next_sequence();
                pending_seq = seq;
                pending_since = now;
                pending_retries = 0;
                cfg_seq = seq;
                if (config_stage == 0) {
                    pending_kind = PENDING_WIFI_SET;
                    do_config_wifi = true;
                } else if (config_stage == 1) {
                    pending_kind = PENDING_MQTT_SET;
                    do_config_mqtt = true;
                } else {
                    pending_kind = PENDING_NTP_SET;
                    do_config_ntp = true;
                }
            } else if (upload_count > 0) {
                upload_item_t *item = &upload_queue[upload_head];
                uint8_t seq = next_sequence();
                pending_kind = PENDING_UPLOAD;
                pending_seq = seq;
                pending_since = now;
                pending_retries = 0;
                up_seq = seq;
                local_upload_len = item->len;
                if (item->len > 0) {
                    memcpy(local_upload, item->data, item->len);
                }
                local_upload_rssi = item->rssi;
                local_upload_age_ms = item->age_ms +
                    (uint32_t)ST2MS(chVTTimeElapsedSinceX(item->queued_at));
                pending_upload_item = *item;
                pending_upload_item.age_ms = local_upload_age_ms;
                pending_upload_item.queued_at = now;
                upload_head = (uint8_t)((upload_head + 1u) % UPLOAD_QUEUE_LEN);
                upload_count--;
                uploads_sent++;
            } else if ((do_ping_now ||
                        chVTTimeElapsedSinceX(last_ping_time) >=
                            MS2ST(PING_INTERVAL_MS)) &&
                       pending_kind == PENDING_NONE) {
                uint8_t seq = next_sequence();
                pending_kind = PENDING_PING;
                pending_seq = seq;
                pending_since = now;
                last_ping_time = now;
                pings_sent++;
                up_seq = seq;
                do_ping_now = true;
            }
        }

        if (!esp_ready && chVTTimeElapsedSinceX(reset_time) >=
                            MS2ST(ESP_READY_TIMEOUT_MS) && !do_reset) {
            do_reset = true;
        }
        state_unlock();

        if (resend_config) {
            if (resend_kind == PENDING_WIFI_SET) {
                send_config_wifi(resend_seq);
            } else if (resend_kind == PENDING_MQTT_SET) {
                send_config_mqtt(resend_seq);
            } else if (resend_kind == PENDING_NTP_SET) {
                send_config_ntp(resend_seq);
            }
        } else if (do_reset) {
            esp_reset();
        } else if (do_config_wifi) {
            send_config_wifi(cfg_seq);
        } else if (do_config_mqtt) {
            send_config_mqtt(cfg_seq);
        } else if (do_config_ntp) {
            send_config_ntp(cfg_seq);
        } else if (up_seq != 0 && pending_kind == PENDING_UPLOAD) {
            send_upload_now(up_seq, local_upload, local_upload_len,
                            local_upload_rssi, local_upload_age_ms);
        } else if (do_ping_now && up_seq != 0) {
            send_frame(UKHAS_MSG_PING, up_seq, 0, ping_payload, sizeof(ping_payload));
        }

        chThdSleepMilliseconds(1);
    }
}

void link_start(void)
{
    chMtxObjectInit(&state_mutex);
    chThdCreateStatic(waLinkThread, sizeof(waLinkThread), NORMALPRIO + 1,
                      link_thread, NULL);
}

void link_request_ping(void)
{
    state_lock();
    ping_requested = true;
    state_unlock();
}

void link_request_reset(void)
{
    state_lock();
    reset_requested = true;
    state_unlock();
}

void link_notify_config_changed(void)
{
    state_lock();
    config_dirty = true;
    config_stage = 0;
    if (pending_kind == PENDING_WIFI_SET ||
        pending_kind == PENDING_MQTT_SET ||
        pending_kind == PENDING_NTP_SET) {
        pending_kind = PENDING_NONE;
        pending_retries = 0;
    }
    state_unlock();
}

bool link_request_upload(const uint8_t *data, uint8_t len, int16_t rssi,
                         uint32_t age_ms)
{
    if (len > UKHAS_UPLOAD_DATA_MAX || (len > 0 && data == NULL)) {
        return false;
    }
    state_lock();
    if (upload_count >= UPLOAD_QUEUE_LEN) {
        uploads_dropped++;
        state_unlock();
        return false;
    }
    upload_item_t *item = &upload_queue[upload_tail];
    if (len > 0) {
        memcpy(item->data, data, len);
    }
    item->len = len;
    item->rssi = rssi;
    item->age_ms = age_ms;
    item->retries = 0;
    item->queued_at = chVTGetSystemTime();
    upload_tail = (uint8_t)((upload_tail + 1u) % UPLOAD_QUEUE_LEN);
    upload_count++;
    state_unlock();
    return true;
}

void link_get_status(link_status_t *out)
{
    state_lock();
    out->esp_ready = esp_ready;
    out->protocol_version = protocol_version;
    out->fw_major = fw_major;
    out->fw_minor = fw_minor;
    out->fw_patch = fw_patch;
    out->wifi_state = wifi_state;
    memcpy(out->wifi_ip, wifi_ip, 4);
    out->mqtt_state = mqtt_state;
    out->time_synced = time_synced;
    out->time_epoch = time_epoch;
    out->esp_free_heap = esp_free_heap;
    out->mqtt_reconnects = mqtt_reconnects;
    out->mqtt_disconnects = mqtt_disconnects;
    out->pings_sent = pings_sent;
    out->pongs_received = pongs_received;
    out->ping_timeouts = ping_timeouts;
    out->pong_errors = pong_errors;
    out->ready_events = ready_events;
    out->rx_frames = rx_frames;
    out->rx_errors = rx_errors;
    out->resets = resets;
    out->config_acks = config_acks;
    out->config_errors = config_errors;
    out->uploads_sent = uploads_sent;
    out->uploads_ok = uploads_ok;
    out->uploads_failed = uploads_failed;
    out->upload_timeouts = upload_timeouts;
    out->uploads_queued = upload_count;
    out->uploads_dropped = uploads_dropped;
    out->uploads_retried = uploads_retried;
    out->esp_watchdog_resets = esp_watchdog_resets;
    out->last_pong_seq = last_pong_seq;
    out->last_pong_len = last_pong_len;
    out->last_upload_status = last_upload_status;
    state_unlock();
}

void link_prepare_passthrough(void)
{
    state_lock();
    passthrough_requested = true;
    state_unlock();
    while (!passthrough_active) {
        chThdSleepMilliseconds(10);
    }
}

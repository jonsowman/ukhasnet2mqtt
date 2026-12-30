#include "osapi.h"
#include "user_interface.h"
#include "sntp.h"
#include "mqtt.h"
#include "net.h"
#include "link_protocol.h"
#include "ukhasnet_packet.h"
#include "user_config.h"

#define NET_UPLOAD_TIMEOUT_MS 5000u
#define NET_MQTT_RESTART_MS   1500u
#define NET_TOPIC_PREFIX      "ukhasnet/v1/rx/"
#define NET_TOPIC_BUF_SIZE    128u
#define NET_JSON_BUF_SIZE     2048u
#define NET_SNTP_TRACK_MS     100u

static net_notify_cb_t notify_cb;

static uint8_t wifi_state;
static uint8_t mqtt_state;
static uint8_t wifi_ip[4];

static char wifi_ssid[UKHAS_WIFI_SSID_MAX + 1];
static char wifi_pass[UKHAS_WIFI_PASS_MAX + 1];
static uint8_t wifi_ssid_len;
static uint8_t wifi_pass_len;

static char mqtt_host[UKHAS_MQTT_HOST_MAX + 1];
static char mqtt_user[UKHAS_MQTT_USER_MAX + 1];
static char mqtt_pass[UKHAS_MQTT_PASS_MAX + 1];
static char gateway_id[UKHAS_MQTT_ORIGIN_MAX + 1];
static uint8_t mqtt_host_len;
static uint8_t mqtt_user_len;
static uint8_t mqtt_pass_len;
static uint8_t gateway_id_len;
static uint16_t mqtt_port;
static bool mqtt_cfg_valid;

static char ntp_host[UKHAS_NTP_HOST_MAX + 1];
static uint8_t ntp_host_len;

static MQTT_Client mqtt_client;
static bool mqtt_client_initialized;
static bool mqtt_ever_connected;
static uint32_t mqtt_reconnect_count;
static uint32_t mqtt_disconnect_count;
static uint8_t mqtt_retry_delay_s;
static os_timer_t mqtt_restart_timer;

static os_timer_t upload_timeout_timer;
static bool upload_pending;
static uint8_t upload_seq;
static char topic_buf[NET_TOPIC_BUF_SIZE];
static char json_buf[NET_JSON_BUF_SIZE];
static char status_topic_buf[NET_TOPIC_BUF_SIZE];
static char status_online_buf[256];
static char status_offline_buf[160];
static int status_online_len;
static ukhasnet_packet_t parsed_packet;

static bool sntp_started;
static bool time_synced;
static uint32_t last_sntp_sec;
static uint32_t time_base_sec;
static uint32_t time_base_us;
static os_timer_t sntp_track_timer;
static bool last_reported_time_synced;
static uint16_t net_status_ticks;

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    bool overflow;
} json_writer_t;

static void send_wifi_state(void)
{
    uint8_t payload[5] = {
        wifi_state, wifi_ip[0], wifi_ip[1], wifi_ip[2], wifi_ip[3]
    };
    if (notify_cb) {
        notify_cb(UKHAS_MSG_WIFI_STATE, 0, UKHAS_LINK_FLAG_EVENT,
                  payload, sizeof(payload));
    }
}

static void send_mqtt_state(void)
{
    uint8_t payload[1] = { mqtt_state };
    if (notify_cb) {
        notify_cb(UKHAS_MSG_MQTT_STATE, 0, UKHAS_LINK_FLAG_EVENT,
                  payload, sizeof(payload));
    }
}

static void send_upload_result(uint8_t seq, uint8_t status)
{
    if (notify_cb) {
        notify_cb(UKHAS_MSG_UPLOAD_RESULT, seq, UKHAS_LINK_FLAG_RESPONSE,
                  &status, 1);
    }
}

static void send_net_status(void)
{
    if (notify_cb == NULL) {
        return;
    }
    uint8_t payload[UKHAS_NET_STATUS_PAYLOAD_LEN];
    os_memset(payload, 0, sizeof(payload));
    payload[0] = time_synced ? 1u : 0u;
    uint32_t epoch = time_synced ? sntp_get_current_timestamp() : 0u;
    uint32_t free_heap = system_get_free_heap_size();
    ukhas_link_put_u32(&payload[1], epoch);
    ukhas_link_put_u32(&payload[5], free_heap);
    ukhas_link_put_u32(&payload[9], mqtt_reconnect_count);
    ukhas_link_put_u32(&payload[13], mqtt_disconnect_count);
    notify_cb(UKHAS_MSG_NET_STATUS, 0, UKHAS_LINK_FLAG_EVENT,
              payload, sizeof(payload));
}

static void sntp_update_clock(void)
{
    if (!sntp_started) {
        return;
    }
    uint32_t ts = sntp_get_current_timestamp();
    if (ts == 0) {
        return;
    }
    uint32_t us = system_get_time();
    if (!time_synced || ts != last_sntp_sec) {
        last_sntp_sec = ts;
        time_base_sec = ts;
        time_base_us = us;
        if (!time_synced) {
            time_synced = true;
        }
    }
}

static void publish_gateway_status(void);

static void sntp_track_cb(void *arg)
{
    (void)arg;
    sntp_update_clock();
    net_status_ticks++;
    if (time_synced != last_reported_time_synced ||
        net_status_ticks >= 50u) {
        if (time_synced != last_reported_time_synced) {
            publish_gateway_status();
        }
        last_reported_time_synced = time_synced;
        net_status_ticks = 0;
        send_net_status();
    }
}

static void sntp_start(void)
{
    if (sntp_started) {
        return;
    }
    sntp_set_timezone(0);
    sntp_setservername(0, ntp_host_len ? ntp_host : "pool.ntp.org");
    sntp_init();
    sntp_started = true;
}

void net_ntp_set(const char *host, uint8_t host_len)
{
    if (host_len == 0 || host_len > UKHAS_NTP_HOST_MAX) {
        return;
    }
    os_memset(ntp_host, 0, sizeof(ntp_host));
    os_memcpy(ntp_host, host, host_len);
    ntp_host_len = host_len;

    if (sntp_started) {
        sntp_stop();
        sntp_started = false;
        time_synced = false;
        last_sntp_sec = 0;
        last_reported_time_synced = false;
        sntp_start();
        send_net_status();
    }
}

static bool format_received_at(char *out, size_t cap, uint32_t age_ms)
{
    sntp_update_clock();
    if (!time_synced) {
        return false;
    }

    uint32_t elapsed_ms = (system_get_time() - time_base_us) / 1000u;
    uint32_t sec = time_base_sec + elapsed_ms / 1000u;
    uint32_t ms = elapsed_ms % 1000u;

    uint32_t age_s = age_ms / 1000u;
    uint32_t age_rem = age_ms % 1000u;
    if (sec < age_s) {
        return false;
    }
    sec -= age_s;
    if (ms >= age_rem) {
        ms -= age_rem;
    } else {
        ms = ms + 1000u - age_rem;
        if (sec == 0) {
            return false;
        }
        sec--;
    }

    uint32_t days = sec / 86400u;
    uint32_t sod = sec % 86400u;
    uint32_t hour = sod / 3600u;
    uint32_t min = (sod % 3600u) / 60u;
    uint32_t second = sod % 60u;

    /* Howard Hinnant civil_from_days. */
    uint32_t z = days + 719468u;
    uint32_t era = z / 146097u;
    uint32_t doe = z - era * 146097u;
    uint32_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int32_t year = (int32_t)yoe + (int32_t)era * 400;
    uint32_t doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    uint32_t mp = (5u * doy + 2u) / 153u;
    uint32_t day = doy - (153u * mp + 2u) / 5u + 1u;
    int32_t month = (int32_t)mp + (mp < 10u ? 3 : -9);
    if (month <= 2) {
        year++;
    }

    int len = os_sprintf(out, "%04d-%02d-%02dT%02u:%02u:%02u.%03uZ",
                         (int)year, (int)month, (unsigned int)day,
                         (unsigned int)hour, (unsigned int)min,
                         (unsigned int)second, (unsigned int)ms);
    return len > 0 && (size_t)len < cap;
}

static void jw_init(json_writer_t *w, char *buf, size_t cap)
{
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->overflow = false;
}

static void jw_putc(json_writer_t *w, char c)
{
    if (w->overflow) {
        return;
    }
    if (w->len + 1 >= w->cap) {
        w->overflow = true;
        return;
    }
    w->buf[w->len++] = c;
}

static void jw_puts(json_writer_t *w, const char *s)
{
    while (*s) {
        jw_putc(w, *s++);
    }
}

static void jw_put_uint(json_writer_t *w, uint32_t v)
{
    char tmp[11];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0 && n < (int)sizeof(tmp));
    while (n > 0) {
        jw_putc(w, tmp[--n]);
    }
}

static void jw_put_int(json_writer_t *w, int32_t v)
{
    if (v < 0) {
        jw_putc(w, '-');
        uint32_t mag = (uint32_t)(-(v + 1)) + 1u;
        jw_put_uint(w, mag);
    } else {
        jw_put_uint(w, (uint32_t)v);
    }
}

static void jw_json_string(json_writer_t *w, const uint8_t *s, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    jw_putc(w, '"');
    for (size_t i = 0; i < len; i++) {
        uint8_t c = s[i];
        if (c == '"' || c == '\\') {
            jw_putc(w, '\\');
            jw_putc(w, (char)c);
        } else if (c < 0x20u || c >= 0x7Fu) {
            jw_puts(w, "\\u00");
            jw_putc(w, hex[(c >> 4) & 0x0Fu]);
            jw_putc(w, hex[c & 0x0Fu]);
        } else {
            jw_putc(w, (char)c);
        }
    }
    jw_putc(w, '"');
}

static void jw_json_cstr(json_writer_t *w, const char *s)
{
    size_t len = 0;
    while (s[len]) {
        len++;
    }
    jw_json_string(w, (const uint8_t *)s, len);
}

static void jw_number_token(json_writer_t *w, const uint8_t *s, size_t len)
{
    size_t i = 0;
    if (i < len && s[i] == '+') {
        i++;
    } else if (i < len && s[i] == '-') {
        jw_putc(w, '-');
        i++;
    }
    size_t int_start = i;
    while (i < len && s[i] >= '0' && s[i] <= '9') {
        i++;
    }
    size_t int_end = i;
    while (int_end > int_start + 1 && s[int_start] == '0') {
        int_start++;
    }
    for (size_t j = int_start; j < int_end; j++) {
        jw_putc(w, (char)s[j]);
    }
    for (size_t j = int_end; j < len; j++) {
        jw_putc(w, (char)s[j]);
    }
}

static void jw_field_values(json_writer_t *w, const uint8_t *raw,
                            const ukhasnet_field_t *field)
{
    if (field->code == 'Z') {
        jw_puts(w, field->zombie_value ? "true" : "false");
        return;
    }
    if (field->value_len == 0) {
        return;
    }

    const uint8_t *v = raw + field->value_offset;
    uint8_t start = 0;
    bool first = true;
    for (uint8_t i = 0; i <= field->value_len; i++) {
        if (i == field->value_len || v[i] == ',') {
            if (!first) {
                jw_putc(w, ',');
            }
            first = false;
            if (i == start) {
                jw_puts(w, "null");
            } else {
                jw_number_token(w, v + start, (size_t)(i - start));
            }
            start = (uint8_t)(i + 1);
        }
    }
}

static void jw_path_array(json_writer_t *w, const uint8_t *raw,
                          const ukhasnet_packet_t *pkt)
{
    size_t start = 0;
    jw_putc(w, '[');
    for (size_t i = 0; i <= pkt->path_len; i++) {
        if (i == pkt->path_len || raw[pkt->path_offset + i] == ',') {
            if (start > 0) {
                jw_putc(w, ',');
            }
            jw_json_string(w, raw + pkt->path_offset + start, i - start);
            start = i + 1;
        }
    }
    jw_putc(w, ']');
}

static int build_packet_json(const uint8_t *raw, uint8_t len,
                             int16_t rssi, uint32_t age_ms,
                             const char *received_at, bool valid)
{
    json_writer_t w;
    jw_init(&w, json_buf, sizeof(json_buf));

    jw_puts(&w, "{\"schema\":\"ukhasnet.packet.v1\",\"gateway\":");
    jw_json_string(&w, (const uint8_t *)gateway_id, gateway_id_len);
    jw_puts(&w, ",\"received_at\":\"");
    jw_puts(&w, received_at);
    jw_puts(&w, "\",\"rssi_dbm\":");
    jw_put_int(&w, rssi);
    jw_puts(&w, ",\"age_ms\":");
    jw_put_uint(&w, age_ms);
    jw_puts(&w, ",\"packet\":{\"valid\":");
    if (valid) {
        jw_puts(&w, "true,\"raw\":");
        jw_json_string(&w, raw, len);
        jw_puts(&w, ",\"length\":");
        jw_put_uint(&w, len);
        jw_puts(&w, ",\"ttl\":");
        jw_put_uint(&w, parsed_packet.ttl);
        jw_puts(&w, ",\"sequence\":\"");
        jw_putc(&w, parsed_packet.sequence);
        jw_puts(&w, "\",\"path\":");
        jw_path_array(&w, raw, &parsed_packet);
        jw_puts(&w, ",\"origin\":");
        jw_json_string(&w, raw + parsed_packet.origin_offset,
                       parsed_packet.origin_len);
        jw_puts(&w, ",\"fields\":[");
        for (uint8_t i = 0; i < parsed_packet.field_count; i++) {
            if (i > 0) {
                jw_putc(&w, ',');
            }
            jw_puts(&w, "{\"code\":\"");
            jw_putc(&w, (char)parsed_packet.fields[i].code);
            jw_puts(&w, "\",\"values\":[");
            jw_field_values(&w, raw, &parsed_packet.fields[i]);
            jw_puts(&w, "]}");
        }
        jw_putc(&w, ']');
        if (parsed_packet.has_comment) {
            jw_puts(&w, ",\"comment\":");
            jw_json_string(&w, raw + parsed_packet.comment_offset,
                           parsed_packet.comment_len);
        }
    } else {
        jw_puts(&w, "false,\"raw\":");
        jw_json_string(&w, raw, len);
        jw_puts(&w, ",\"length\":");
        jw_put_uint(&w, len);
        jw_puts(&w, ",\"error\":");
        jw_json_cstr(&w, parsed_packet.error ? parsed_packet.error
                                              : "invalid packet");
    }
    jw_puts(&w, "}}");

    if (w.overflow || w.len >= sizeof(json_buf)) {
        return -1;
    }
    json_buf[w.len] = '\0';
    return (int)w.len;
}

static bool build_topic(bool valid, const uint8_t *raw,
                        const ukhasnet_packet_t *pkt)
{
    static const char prefix[] = NET_TOPIC_PREFIX;
    const uint8_t *origin;
    size_t origin_len;

    if (valid) {
        origin = raw + pkt->origin_offset;
        origin_len = pkt->origin_len;
    } else {
        origin = (const uint8_t *)"_invalid";
        origin_len = 8u;
    }

    size_t prefix_len = sizeof(prefix) - 1u;
    size_t total = prefix_len + gateway_id_len + 1u + origin_len;
    if (total >= sizeof(topic_buf)) {
        return false;
    }
    size_t pos = 0;
    os_memcpy(topic_buf + pos, prefix, prefix_len);
    pos += prefix_len;
    os_memcpy(topic_buf + pos, gateway_id, gateway_id_len);
    pos += gateway_id_len;
    topic_buf[pos++] = '/';
    os_memcpy(topic_buf + pos, origin, origin_len);
    pos += origin_len;
    topic_buf[pos] = '\0';
    return true;
}

static void mqtt_restart_cb(void *arg);

static void schedule_mqtt_restart(uint32_t delay_ms)
{
    os_timer_disarm(&mqtt_restart_timer);
    os_timer_setfn(&mqtt_restart_timer, mqtt_restart_cb, NULL);
    os_timer_arm(&mqtt_restart_timer, delay_ms, 0);
}

static void build_gateway_status_strings(void)
{
    sntp_update_clock();
    os_sprintf(status_topic_buf, "ukhasnet/v1/status/%s", gateway_id);
    os_sprintf(status_offline_buf,
               "{\"schema\":\"ukhasnet.status.v1\",\"gateway\":\"%s\","
               "\"online\":false}",
               gateway_id);
    status_online_len = os_sprintf(
        status_online_buf,
        "{\"schema\":\"ukhasnet.status.v1\",\"gateway\":\"%s\","
        "\"online\":true,\"firmware\":\"%s\",\"time_synced\":%s,"
        "\"free_heap\":%u}",
        gateway_id, UKHAS_FW_VERSION,
        time_synced ? "true" : "false",
        (unsigned int)system_get_free_heap_size());
}

static void publish_gateway_status(void)
{
    if (!mqtt_client_initialized || mqtt_state != UKHAS_MQTT_CONNECTED) {
        return;
    }
    build_gateway_status_strings();
    if (status_online_len > 0) {
        MQTT_Publish(&mqtt_client, status_topic_buf, status_online_buf,
                     status_online_len, 0, 1);
    }
}

static void mqtt_connected_cb(uint32_t *args)
{
    (void)args;
    mqtt_state = UKHAS_MQTT_CONNECTED;
    if (mqtt_ever_connected) {
        mqtt_reconnect_count++;
    } else {
        mqtt_ever_connected = true;
    }
    mqtt_retry_delay_s = 5u;
    send_mqtt_state();
    publish_gateway_status();
    send_net_status();
}

static void mqtt_disconnected_cb(uint32_t *args)
{
    (void)args;
    mqtt_state = UKHAS_MQTT_DISCONNECTED;
    mqtt_disconnect_count++;
    send_mqtt_state();
    if (upload_pending) {
        upload_pending = false;
        os_timer_disarm(&upload_timeout_timer);
        send_upload_result(upload_seq, UKHAS_UPLOAD_FAILED);
    }
    uint32_t delay = (uint32_t)mqtt_retry_delay_s * 1000u;
    if (mqtt_retry_delay_s < 60u) {
        mqtt_retry_delay_s = (uint8_t)(mqtt_retry_delay_s * 2u);
    }
    schedule_mqtt_restart(delay);
    send_net_status();
}

static void mqtt_published_cb(uint32_t *args)
{
    (void)args;
    if (upload_pending) {
        upload_pending = false;
        os_timer_disarm(&upload_timeout_timer);
        send_upload_result(upload_seq, UKHAS_UPLOAD_OK);
    }
}

static void mqtt_timeout_cb(uint32_t *args)
{
    (void)args;
    if (upload_pending) {
        upload_pending = false;
        os_timer_disarm(&upload_timeout_timer);
        send_upload_result(upload_seq, UKHAS_UPLOAD_TIMEOUT);
    }
}

static void upload_timeout_cb(void *arg)
{
    (void)arg;
    if (upload_pending) {
        upload_pending = false;
        send_upload_result(upload_seq, UKHAS_UPLOAD_TIMEOUT);
    }
}

static void mqtt_start(void)
{
    if (mqtt_client_initialized || !mqtt_cfg_valid ||
        wifi_state != UKHAS_WIFI_GOT_IP) {
        return;
    }

    uint8_t mac[6] = {0};
    char client_id[32];
    wifi_get_macaddr(STATION_IF, mac);
    os_sprintf(client_id, "ukhas-%02x%02x%02x%02x%02x%02x",
               mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    build_gateway_status_strings();
    MQTT_InitConnection(&mqtt_client, (uint8_t *)mqtt_host, mqtt_port, SEC_NONSSL);
    MQTT_InitClient(&mqtt_client, (uint8_t *)client_id,
                    mqtt_user_len ? (uint8_t *)mqtt_user : NULL,
                    mqtt_pass_len ? (uint8_t *)mqtt_pass : NULL,
                    MQTT_KEEPALIVE, 1);
    MQTT_InitLWT(&mqtt_client, (uint8_t *)status_topic_buf,
                 (uint8_t *)status_offline_buf, 1, 1);
    MQTT_OnConnected(&mqtt_client, mqtt_connected_cb);
    MQTT_OnDisconnected(&mqtt_client, mqtt_disconnected_cb);
    MQTT_OnPublished(&mqtt_client, mqtt_published_cb);
    MQTT_OnTimeout(&mqtt_client, mqtt_timeout_cb);
    mqtt_client_initialized = true;
    mqtt_state = UKHAS_MQTT_CONNECTING;
    send_mqtt_state();
    MQTT_Connect(&mqtt_client);
}

static void mqtt_restart_cb(void *arg)
{
    (void)arg;
    if (!mqtt_cfg_valid || wifi_state != UKHAS_WIFI_GOT_IP) {
        return;
    }
    if (!mqtt_client_initialized) {
        mqtt_start();
        return;
    }
    if (mqtt_state == UKHAS_MQTT_CONNECTED ||
        mqtt_state == UKHAS_MQTT_CONNECTING) {
        return;
    }
    mqtt_state = UKHAS_MQTT_CONNECTING;
    send_mqtt_state();
    MQTT_Connect(&mqtt_client);
}

static void wifi_event_handler(System_Event_t *event)
{
    if (event->event == EVENT_STAMODE_CONNECTED) {
        wifi_state = UKHAS_WIFI_CONNECTED;
        send_wifi_state();
    } else if (event->event == EVENT_STAMODE_GOT_IP) {
        const uint8_t *ip = (const uint8_t *)&event->event_info.got_ip.ip.addr;
        os_memcpy(wifi_ip, ip, 4);
        wifi_state = UKHAS_WIFI_GOT_IP;
        send_wifi_state();
        sntp_start();
        if (!mqtt_client_initialized) {
            mqtt_start();
        } else if (mqtt_state != UKHAS_MQTT_CONNECTED) {
            schedule_mqtt_restart(NET_MQTT_RESTART_MS);
        }
    } else if (event->event == EVENT_STAMODE_DISCONNECTED) {
        os_memset(wifi_ip, 0, sizeof(wifi_ip));
        wifi_state = UKHAS_WIFI_DISCONNECTED;
        send_wifi_state();
        if (mqtt_state != UKHAS_MQTT_IDLE) {
            mqtt_state = UKHAS_MQTT_DISCONNECTED;
            send_mqtt_state();
        }
        if (upload_pending) {
            upload_pending = false;
            os_timer_disarm(&upload_timeout_timer);
            send_upload_result(upload_seq, UKHAS_UPLOAD_FAILED);
        }
        send_net_status();
    }
}

void net_init(net_notify_cb_t cb)
{
    notify_cb = cb;
    wifi_state = UKHAS_WIFI_IDLE;
    mqtt_state = UKHAS_MQTT_IDLE;
    mqtt_retry_delay_s = 5u;
    os_memset(wifi_ip, 0, sizeof(wifi_ip));

    wifi_set_event_handler_cb(wifi_event_handler);
    wifi_set_opmode_current(STATION_MODE);
    wifi_station_set_auto_connect(1);

    os_timer_disarm(&upload_timeout_timer);
    os_timer_setfn(&upload_timeout_timer, upload_timeout_cb, NULL);
    os_timer_disarm(&mqtt_restart_timer);
    os_timer_setfn(&mqtt_restart_timer, mqtt_restart_cb, NULL);
    os_timer_disarm(&sntp_track_timer);
    os_timer_setfn(&sntp_track_timer, sntp_track_cb, NULL);
    os_timer_arm(&sntp_track_timer, NET_SNTP_TRACK_MS, 1);
}

void net_wifi_set(const char *ssid, uint8_t ssid_len,
                  const char *pass, uint8_t pass_len)
{
    if (ssid_len > UKHAS_WIFI_SSID_MAX || pass_len > UKHAS_WIFI_PASS_MAX) {
        return;
    }

    os_memset(wifi_ssid, 0, sizeof(wifi_ssid));
    os_memset(wifi_pass, 0, sizeof(wifi_pass));
    os_memcpy(wifi_ssid, ssid, ssid_len);
    os_memcpy(wifi_pass, pass, pass_len);
    wifi_ssid_len = ssid_len;
    wifi_pass_len = pass_len;

    if (wifi_ssid_len == 0) {
        wifi_station_disconnect();
        wifi_state = UKHAS_WIFI_IDLE;
        os_memset(wifi_ip, 0, sizeof(wifi_ip));
        send_wifi_state();
        return;
    }

    struct station_config cfg;
    os_memset(&cfg, 0, sizeof(cfg));
    os_memcpy(cfg.ssid, wifi_ssid, wifi_ssid_len);
    os_memcpy(cfg.password, wifi_pass, wifi_pass_len);

    wifi_station_disconnect();
    wifi_set_opmode_current(STATION_MODE);
    wifi_station_set_config_current(&cfg);
    wifi_station_set_auto_connect(1);
    wifi_state = UKHAS_WIFI_CONNECTING;
    os_memset(wifi_ip, 0, sizeof(wifi_ip));
    send_wifi_state();
    wifi_station_connect();
}

void net_mqtt_set(const char *host, uint8_t host_len, uint16_t port,
                  const char *user, uint8_t user_len,
                  const char *pass, uint8_t pass_len,
                  const char *origin, uint8_t origin_len)
{
    if (host_len > UKHAS_MQTT_HOST_MAX ||
        user_len > UKHAS_MQTT_USER_MAX ||
        pass_len > UKHAS_MQTT_PASS_MAX ||
        origin_len > UKHAS_MQTT_ORIGIN_MAX) {
        return;
    }

    os_memset(mqtt_host, 0, sizeof(mqtt_host));
    os_memset(mqtt_user, 0, sizeof(mqtt_user));
    os_memset(mqtt_pass, 0, sizeof(mqtt_pass));
    os_memset(gateway_id, 0, sizeof(gateway_id));
    os_memcpy(mqtt_host, host, host_len);
    os_memcpy(mqtt_user, user, user_len);
    os_memcpy(mqtt_pass, pass, pass_len);
    os_memcpy(gateway_id, origin, origin_len);
    mqtt_host_len = host_len;
    mqtt_user_len = user_len;
    mqtt_pass_len = pass_len;
    gateway_id_len = origin_len;
    mqtt_port = port;
    mqtt_cfg_valid = (host_len > 0 && port > 0 && origin_len > 0);

    mqtt_state = UKHAS_MQTT_IDLE;
    mqtt_retry_delay_s = 5u;
    send_mqtt_state();

    if (mqtt_client_initialized) {
        MQTT_DeleteClient(&mqtt_client);
        mqtt_client_initialized = false;
    }

    os_timer_disarm(&mqtt_restart_timer);
    if (mqtt_cfg_valid) {
        schedule_mqtt_restart(NET_MQTT_RESTART_MS);
    }
}

void net_upload(uint8_t seq, const uint8_t *data, uint8_t len,
                int16_t rssi, uint32_t age_ms)
{
    if (len > UKHAS_UPLOAD_DATA_MAX || gateway_id_len == 0) {
        send_upload_result(seq, UKHAS_UPLOAD_INVALID);
        return;
    }
    if (mqtt_state != UKHAS_MQTT_CONNECTED) {
        send_upload_result(seq, UKHAS_UPLOAD_NOT_READY);
        return;
    }
    if (upload_pending) {
        send_upload_result(seq, UKHAS_UPLOAD_BUSY);
        return;
    }

    char received_at[32];
    if (!format_received_at(received_at, sizeof(received_at), age_ms)) {
        send_upload_result(seq, UKHAS_UPLOAD_NOT_READY);
        return;
    }

    bool valid = ukhasnet_parse(data, len, &parsed_packet);
    if (!build_topic(valid, data, &parsed_packet)) {
        send_upload_result(seq, UKHAS_UPLOAD_INVALID);
        return;
    }

    int json_len = build_packet_json(data, len, rssi, age_ms,
                                     received_at, valid);
    if (json_len <= 0) {
        send_upload_result(seq, UKHAS_UPLOAD_INVALID);
        return;
    }

    if (!MQTT_Publish(&mqtt_client, topic_buf, json_buf, json_len, 1, 0)) {
        send_upload_result(seq, UKHAS_UPLOAD_FAILED);
        return;
    }

    upload_pending = true;
    upload_seq = seq;
    os_timer_disarm(&upload_timeout_timer);
    os_timer_arm(&upload_timeout_timer, NET_UPLOAD_TIMEOUT_MS, 0);
}

uint8_t net_wifi_state(void)
{
    return wifi_state;
}

uint8_t net_mqtt_state(void)
{
    return mqtt_state;
}

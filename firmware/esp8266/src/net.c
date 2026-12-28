#include "osapi.h"
#include "user_interface.h"
#include "mqtt.h"
#include "net.h"
#include "link_protocol.h"

#define NET_UPLOAD_TIMEOUT_MS 5000u
#define NET_MQTT_RESTART_MS   1500u
#define NET_TOPIC_PREFIX      "esp_868/"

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
static char mqtt_origin[UKHAS_MQTT_ORIGIN_MAX + 1];
static uint8_t mqtt_host_len;
static uint8_t mqtt_user_len;
static uint8_t mqtt_pass_len;
static uint8_t mqtt_origin_len;
static uint16_t mqtt_port;
static bool mqtt_cfg_valid;

static MQTT_Client mqtt_client;
static bool mqtt_client_initialized;
static os_timer_t mqtt_restart_timer;

static os_timer_t upload_timeout_timer;
static bool upload_pending;
static uint8_t upload_seq;
static char topic_buf[64];
static char json_buf[640];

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

static void mqtt_connected_cb(uint32_t *args)
{
    (void)args;
    mqtt_state = UKHAS_MQTT_CONNECTED;
    send_mqtt_state();
}

static void mqtt_disconnected_cb(uint32_t *args)
{
    (void)args;
    mqtt_state = UKHAS_MQTT_DISCONNECTED;
    send_mqtt_state();
    if (upload_pending) {
        upload_pending = false;
        os_timer_disarm(&upload_timeout_timer);
        send_upload_result(upload_seq, UKHAS_UPLOAD_FAILED);
    }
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

    MQTT_InitConnection(&mqtt_client, (uint8_t *)mqtt_host, mqtt_port, SEC_NONSSL);
    MQTT_InitClient(&mqtt_client, (uint8_t *)client_id,
                    mqtt_user_len ? (uint8_t *)mqtt_user : NULL,
                    mqtt_pass_len ? (uint8_t *)mqtt_pass : NULL,
                    MQTT_KEEPALIVE, 1);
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
    mqtt_start();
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
        mqtt_start();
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
    }
}

void net_init(net_notify_cb_t cb)
{
    notify_cb = cb;
    wifi_state = UKHAS_WIFI_IDLE;
    mqtt_state = UKHAS_MQTT_IDLE;
    os_memset(wifi_ip, 0, sizeof(wifi_ip));

    wifi_set_event_handler_cb(wifi_event_handler);
    wifi_set_opmode_current(STATION_MODE);
    wifi_station_set_auto_connect(1);

    os_timer_disarm(&upload_timeout_timer);
    os_timer_setfn(&upload_timeout_timer, upload_timeout_cb, NULL);
    os_timer_disarm(&mqtt_restart_timer);
    os_timer_setfn(&mqtt_restart_timer, mqtt_restart_cb, NULL);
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
    os_memset(mqtt_origin, 0, sizeof(mqtt_origin));
    os_memcpy(mqtt_host, host, host_len);
    os_memcpy(mqtt_user, user, user_len);
    os_memcpy(mqtt_pass, pass, pass_len);
    os_memcpy(mqtt_origin, origin, origin_len);
    mqtt_host_len = host_len;
    mqtt_user_len = user_len;
    mqtt_pass_len = pass_len;
    mqtt_origin_len = origin_len;
    mqtt_port = port;
    mqtt_cfg_valid = (host_len > 0 && port > 0 && origin_len > 0);

    mqtt_state = UKHAS_MQTT_IDLE;
    send_mqtt_state();

    if (mqtt_client_initialized) {
        MQTT_DeleteClient(&mqtt_client);
        mqtt_client_initialized = false;
    }

    os_timer_disarm(&mqtt_restart_timer);
    if (mqtt_cfg_valid) {
        os_timer_arm(&mqtt_restart_timer, NET_MQTT_RESTART_MS, 0);
    }
}

static int json_escape(char *out, int cap, const uint8_t *in, uint8_t len)
{
    static const char hex[] = "0123456789abcdef";
    int pos = 0;

    for (uint8_t i = 0; i < len; i++) {
        uint8_t c = in[i];
        if (c == '"' || c == '\\') {
            if (pos + 2 >= cap) return -1;
            out[pos++] = '\\';
            out[pos++] = (char)c;
        } else if (c < 0x20) {
            if (pos + 6 >= cap) return -1;
            out[pos++] = '\\';
            out[pos++] = 'u';
            out[pos++] = '0';
            out[pos++] = '0';
            out[pos++] = hex[(c >> 4) & 0x0F];
            out[pos++] = hex[c & 0x0F];
        } else {
            if (pos + 1 >= cap) return -1;
            out[pos++] = (char)c;
        }
    }
    out[pos] = '\0';
    return pos;
}

void net_upload(uint8_t seq, const uint8_t *data, uint8_t len,
                int16_t rssi, uint32_t age)
{
    if (len > UKHAS_UPLOAD_DATA_MAX || mqtt_origin_len == 0) {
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

    int topic_len = os_sprintf(topic_buf, NET_TOPIC_PREFIX "%s", mqtt_origin);
    if (topic_len <= 0 || topic_len >= (int)sizeof(topic_buf)) {
        send_upload_result(seq, UKHAS_UPLOAD_INVALID);
        return;
    }

    char e_origin[2 * UKHAS_MQTT_ORIGIN_MAX + 1];
    char e_data[6 * UKHAS_UPLOAD_DATA_MAX + 1];
    if (json_escape(e_origin, sizeof(e_origin),
                    (const uint8_t *)mqtt_origin, mqtt_origin_len) < 0 ||
        json_escape(e_data, sizeof(e_data), data, len) < 0) {
        send_upload_result(seq, UKHAS_UPLOAD_INVALID);
        return;
    }

    int json_len = os_sprintf(
        json_buf,
        "{\"origin\":\"%s\",\"data\":\"%s\",\"rssi\":%d,\"age\":%u}",
        e_origin, e_data, (int)rssi, (unsigned int)age);
    if (json_len <= 0 || json_len >= (int)sizeof(json_buf)) {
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

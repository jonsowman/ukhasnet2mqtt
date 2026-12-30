#ifndef UKHAS_ESP8266_NET_H
#define UKHAS_ESP8266_NET_H

#include <stdbool.h>
#include <stdint.h>

typedef void (*net_notify_cb_t)(uint8_t type, uint8_t seq, uint8_t flags,
                                const uint8_t *payload, uint8_t len);

void net_init(net_notify_cb_t cb);
void net_wifi_set(const char *ssid, uint8_t ssid_len,
                  const char *pass, uint8_t pass_len);
void net_mqtt_set(const char *host, uint8_t host_len, uint16_t port,
                  const char *user, uint8_t user_len,
                  const char *pass, uint8_t pass_len,
                  const char *origin, uint8_t origin_len);
void net_ntp_set(const char *host, uint8_t host_len);
void net_upload(uint8_t seq, const uint8_t *data, uint8_t len,
                int16_t rssi, uint32_t age_ms);

uint8_t net_wifi_state(void);
uint8_t net_mqtt_state(void);

#endif /* UKHAS_ESP8266_NET_H */

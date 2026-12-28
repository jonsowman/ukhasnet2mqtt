#ifndef UKHAS_STM32_CONFIG_H
#define UKHAS_STM32_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

#define UKHAS_CONFIG_FLASH_ADDR  0x0801F800u
#define UKHAS_CONFIG_MAGIC       0x554B4843u  /* "UKHC" */
#define UKHAS_CONFIG_VERSION     1u

#define UKHAS_CFG_BROKER_MAX     64u
#define UKHAS_CFG_USER_MAX       32u
#define UKHAS_CFG_PASS_MAX       32u
#define UKHAS_CFG_ORIGIN_MAX     32u
#define UKHAS_CFG_WIFI_SSID_MAX  32u
#define UKHAS_CFG_WIFI_PASS_MAX  64u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t broker_port;
    char broker_host[UKHAS_CFG_BROKER_MAX + 1];
    char mqtt_user[UKHAS_CFG_USER_MAX + 1];
    char mqtt_pass[UKHAS_CFG_PASS_MAX + 1];
    char origin[UKHAS_CFG_ORIGIN_MAX + 1];
    char wifi_ssid[UKHAS_CFG_WIFI_SSID_MAX + 1];
    char wifi_pass[UKHAS_CFG_WIFI_PASS_MAX + 1];
    uint32_t crc32;
} ukhas_config_t;

void config_init(void);
const ukhas_config_t *config_get(void);
ukhas_config_t *config_get_mut(void);

bool config_set_broker(const char *host, uint16_t port);
bool config_set_wifi(const char *ssid, const char *pass);
bool config_set_auth(const char *user, const char *pass);
bool config_set_origin(const char *origin);
bool config_clear(void);
bool config_save(void);

#endif /* UKHAS_STM32_CONFIG_H */

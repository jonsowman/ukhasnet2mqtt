#ifndef UKHAS_STM32_CONFIG_H
#define UKHAS_STM32_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

#define UKHAS_CONFIG_FLASH_ADDR   0x0801F000u
#define UKHAS_CONFIG_SLOT_B_ADDR  0x0801F800u
#define UKHAS_CONFIG_FLASH_PAGE   0x800u
#define UKHAS_CONFIG_MAGIC        0x554B4843u  /* "UKHC" */
#define UKHAS_CONFIG_VERSION      2u

#define UKHAS_CFG_BROKER_MAX      64u
#define UKHAS_CFG_USER_MAX        32u
#define UKHAS_CFG_PASS_MAX        32u
#define UKHAS_CFG_ORIGIN_MAX      32u
#define UKHAS_CFG_WIFI_SSID_MAX   32u
#define UKHAS_CFG_WIFI_PASS_MAX   64u
#define UKHAS_CFG_NTP_MAX         64u

#define UKHAS_CFG_SENSOR_INTERVAL_DEFAULT 180u
#define UKHAS_CFG_NTP_DEFAULT            "pool.ntp.org"

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t broker_port;
    uint32_t seq;
    char broker_host[UKHAS_CFG_BROKER_MAX + 1];
    char mqtt_user[UKHAS_CFG_USER_MAX + 1];
    char mqtt_pass[UKHAS_CFG_PASS_MAX + 1];
    char origin[UKHAS_CFG_ORIGIN_MAX + 1];
    char wifi_ssid[UKHAS_CFG_WIFI_SSID_MAX + 1];
    char wifi_pass[UKHAS_CFG_WIFI_PASS_MAX + 1];
    char ntp_host[UKHAS_CFG_NTP_MAX + 1];
    uint16_t sensor_interval_s;
    uint8_t sensor_enabled;
    uint8_t reserved;
    uint32_t crc32;
} ukhas_config_t;

void config_init(void);
const ukhas_config_t *config_get(void);
ukhas_config_t *config_get_mut(void);

bool config_set_broker(const char *host, uint16_t port);
bool config_set_wifi(const char *ssid, const char *pass);
bool config_set_auth(const char *user, const char *pass);
bool config_set_origin(const char *origin);
bool config_set_ntp(const char *host);
bool config_set_sensor(bool enabled, uint16_t interval_s);
bool config_clear(void);
bool config_save(void);

#endif /* UKHAS_STM32_CONFIG_H */

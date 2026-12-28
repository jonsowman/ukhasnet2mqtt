#include "hal.h"
#include "config.h"

#include <stddef.h>
#include <string.h>

static ukhas_config_t config;

static uint32_t crc32_calc(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 1u) {
                crc = (crc >> 1) ^ 0xEDB88320u;
            } else {
                crc >>= 1;
            }
        }
    }
    return ~crc;
}

static bool config_is_valid(const ukhas_config_t *cfg)
{
    if (cfg->magic != UKHAS_CONFIG_MAGIC || cfg->version != UKHAS_CONFIG_VERSION) {
        return false;
    }
    if (cfg->broker_host[UKHAS_CFG_BROKER_MAX] != '\0' ||
        cfg->mqtt_user[UKHAS_CFG_USER_MAX] != '\0' ||
        cfg->mqtt_pass[UKHAS_CFG_PASS_MAX] != '\0' ||
        cfg->origin[UKHAS_CFG_ORIGIN_MAX] != '\0' ||
        cfg->wifi_ssid[UKHAS_CFG_WIFI_SSID_MAX] != '\0' ||
        cfg->wifi_pass[UKHAS_CFG_WIFI_PASS_MAX] != '\0') {
        return false;
    }
    uint32_t expected = crc32_calc((const uint8_t *)cfg,
                                   offsetof(ukhas_config_t, crc32));
    return cfg->crc32 == expected;
}

static void config_defaults(ukhas_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->magic = UKHAS_CONFIG_MAGIC;
    cfg->version = UKHAS_CONFIG_VERSION;
    cfg->broker_port = 1883;
    strcpy(cfg->origin, "CHANGEME");
}

void config_init(void)
{
    const ukhas_config_t *flash = (const ukhas_config_t *)UKHAS_CONFIG_FLASH_ADDR;
    if (config_is_valid(flash)) {
        memcpy(&config, flash, sizeof(config));
    } else {
        config_defaults(&config);
    }
}

const ukhas_config_t *config_get(void)
{
    return &config;
}

ukhas_config_t *config_get_mut(void)
{
    return &config;
}

static void flash_wait(void)
{
    while (FLASH->SR & FLASH_SR_BSY) {
    }
}

bool config_save(void)
{
    config.magic = UKHAS_CONFIG_MAGIC;
    config.version = UKHAS_CONFIG_VERSION;
    config.crc32 = crc32_calc((const uint8_t *)&config,
                              offsetof(ukhas_config_t, crc32));

    uint8_t *src = (uint8_t *)&config;
    size_t len = sizeof(config);
    if (len & 1u) {
        return false;
    }

    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = 0x45670123u;
        FLASH->KEYR = 0xCDEF89ABu;
    }
    if (FLASH->CR & FLASH_CR_LOCK) {
        return false;
    }

    FLASH->SR = FLASH_SR_EOP | FLASH_SR_PGERR | FLASH_SR_WRPRTERR;
    flash_wait();
    FLASH->CR |= FLASH_CR_PER;
    FLASH->AR = UKHAS_CONFIG_FLASH_ADDR;
    FLASH->CR |= FLASH_CR_STRT;
    flash_wait();
    FLASH->CR &= ~FLASH_CR_PER;
    FLASH->SR = FLASH_SR_EOP;

    bool ok = true;
    for (size_t i = 0; i < len; i += 2) {
        uint16_t hw = (uint16_t)src[i] | ((uint16_t)src[i + 1] << 8);
        flash_wait();
        FLASH->CR |= FLASH_CR_PG;
        *(volatile uint16_t *)(UKHAS_CONFIG_FLASH_ADDR + i) = hw;
        flash_wait();
        FLASH->CR &= ~FLASH_CR_PG;
        if (FLASH->SR & (FLASH_SR_PGERR | FLASH_SR_WRPRTERR)) {
            ok = false;
            break;
        }
    }
    FLASH->CR |= FLASH_CR_LOCK;

    if (!ok) {
        return false;
    }
    return config_is_valid((const ukhas_config_t *)UKHAS_CONFIG_FLASH_ADDR);
}

bool config_set_broker(const char *host, uint16_t port)
{
    size_t len = strlen(host);
    if (len == 0 || len > UKHAS_CFG_BROKER_MAX || port == 0) {
        return false;
    }
    memset(config.broker_host, 0, sizeof(config.broker_host));
    memcpy(config.broker_host, host, len);
    config.broker_port = port;
    return config_save();
}

bool config_set_wifi(const char *ssid, const char *pass)
{
    size_t ssid_len = strlen(ssid);
    size_t pass_len = strlen(pass);
    if (ssid_len == 0 || ssid_len > UKHAS_CFG_WIFI_SSID_MAX ||
        pass_len > UKHAS_CFG_WIFI_PASS_MAX) {
        return false;
    }
    memset(config.wifi_ssid, 0, sizeof(config.wifi_ssid));
    memset(config.wifi_pass, 0, sizeof(config.wifi_pass));
    memcpy(config.wifi_ssid, ssid, ssid_len);
    memcpy(config.wifi_pass, pass, pass_len);
    return config_save();
}

bool config_set_auth(const char *user, const char *pass)
{
    size_t user_len = strlen(user);
    size_t pass_len = strlen(pass);
    if (user_len > UKHAS_CFG_USER_MAX || pass_len > UKHAS_CFG_PASS_MAX) {
        return false;
    }
    memset(config.mqtt_user, 0, sizeof(config.mqtt_user));
    memset(config.mqtt_pass, 0, sizeof(config.mqtt_pass));
    memcpy(config.mqtt_user, user, user_len);
    memcpy(config.mqtt_pass, pass, pass_len);
    return config_save();
}

bool config_set_origin(const char *origin)
{
    size_t len = strlen(origin);
    if (len == 0 || len > UKHAS_CFG_ORIGIN_MAX) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        char c = origin[i];
        if (!((c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.')) {
            return false;
        }
    }
    memset(config.origin, 0, sizeof(config.origin));
    memcpy(config.origin, origin, len);
    return config_save();
}

bool config_clear(void)
{
    config_defaults(&config);
    return config_save();
}

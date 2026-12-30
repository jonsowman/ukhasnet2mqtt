#include "hal.h"
#include "config.h"

#include <stddef.h>
#include <string.h>

#define UKHAS_CONFIG_SLOT_COUNT 2u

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
} ukhas_config_v1_t;

static ukhas_config_t config;
static uint8_t active_slot = 1u;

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

static bool valid_node_id(const char *id)
{
    size_t len = strlen(id);
    if (len == 0 || len > 16u) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        char c = id[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
            return false;
        }
    }
    return true;
}

static uint32_t config_flash_addr(uint8_t slot)
{
    return slot == 0 ? UKHAS_CONFIG_FLASH_ADDR : UKHAS_CONFIG_SLOT_B_ADDR;
}

static bool config_is_valid(const ukhas_config_t *cfg)
{
    if (cfg->magic != UKHAS_CONFIG_MAGIC ||
        cfg->version != UKHAS_CONFIG_VERSION) {
        return false;
    }
    if (cfg->broker_host[UKHAS_CFG_BROKER_MAX] != '\0' ||
        cfg->mqtt_user[UKHAS_CFG_USER_MAX] != '\0' ||
        cfg->mqtt_pass[UKHAS_CFG_PASS_MAX] != '\0' ||
        cfg->origin[UKHAS_CFG_ORIGIN_MAX] != '\0' ||
        cfg->wifi_ssid[UKHAS_CFG_WIFI_SSID_MAX] != '\0' ||
        cfg->wifi_pass[UKHAS_CFG_WIFI_PASS_MAX] != '\0' ||
        cfg->ntp_host[UKHAS_CFG_NTP_MAX] != '\0') {
        return false;
    }
    if (!valid_node_id(cfg->origin)) {
        return false;
    }
    if (cfg->sensor_interval_s == 0 ||
        cfg->sensor_enabled > 1u ||
        cfg->broker_port == 0) {
        return false;
    }
    uint32_t expected = crc32_calc((const uint8_t *)cfg,
                                   offsetof(ukhas_config_t, crc32));
    return cfg->crc32 == expected;
}

static bool legacy_is_valid(const ukhas_config_v1_t *cfg)
{
    if (cfg->magic != UKHAS_CONFIG_MAGIC || cfg->version != 1u) {
        return false;
    }
    if (cfg->broker_host[UKHAS_CFG_BROKER_MAX] != '\0' ||
        cfg->mqtt_user[UKHAS_CFG_USER_MAX] != '\0' ||
        cfg->mqtt_pass[UKHAS_CFG_PASS_MAX] != '\0' ||
        cfg->origin[UKHAS_CFG_ORIGIN_MAX] != '\0' ||
        cfg->wifi_ssid[UKHAS_CFG_WIFI_SSID_MAX] != '\0' ||
        cfg->wifi_pass[UKHAS_CFG_WIFI_PASS_MAX] != '\0' ||
        cfg->broker_port == 0) {
        return false;
    }
    uint32_t expected = crc32_calc((const uint8_t *)cfg,
                                   offsetof(ukhas_config_v1_t, crc32));
    return cfg->crc32 == expected;
}

static void config_defaults(ukhas_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->magic = UKHAS_CONFIG_MAGIC;
    cfg->version = UKHAS_CONFIG_VERSION;
    cfg->broker_port = 1883;
    strcpy(cfg->origin, "CHANGEME");
    strcpy(cfg->ntp_host, UKHAS_CFG_NTP_DEFAULT);
    cfg->sensor_interval_s = UKHAS_CFG_SENSOR_INTERVAL_DEFAULT;
    cfg->sensor_enabled = 1u;
}

static void flash_wait(void)
{
    while (FLASH->SR & FLASH_SR_BSY) {
    }
}

static void flash_unlock(void)
{
    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = 0x45670123u;
        FLASH->KEYR = 0xCDEF89ABu;
    }
}

static bool flash_write_page(uint32_t addr, const uint8_t *data, size_t len)
{
    if (len == 0 || len > UKHAS_CONFIG_FLASH_PAGE || (len & 1u) != 0) {
        return false;
    }

    flash_unlock();
    if (FLASH->CR & FLASH_CR_LOCK) {
        return false;
    }

    FLASH->SR = FLASH_SR_EOP | FLASH_SR_PGERR | FLASH_SR_WRPRTERR;
    flash_wait();
    FLASH->CR |= FLASH_CR_PER;
    FLASH->AR = addr;
    FLASH->CR |= FLASH_CR_STRT;
    flash_wait();
    FLASH->CR &= ~FLASH_CR_PER;
    FLASH->SR = FLASH_SR_EOP;

    bool ok = true;
    for (size_t i = 0; i < len; i += 2) {
        uint16_t hw = (uint16_t)data[i] | ((uint16_t)data[i + 1] << 8);
        flash_wait();
        FLASH->CR |= FLASH_CR_PG;
        *(volatile uint16_t *)(addr + i) = hw;
        flash_wait();
        FLASH->CR &= ~FLASH_CR_PG;
        if (FLASH->SR & (FLASH_SR_PGERR | FLASH_SR_WRPRTERR)) {
            ok = false;
            break;
        }
    }
    FLASH->CR |= FLASH_CR_LOCK;
    return ok;
}

static bool load_new_slot(uint8_t slot, ukhas_config_t *out)
{
    const ukhas_config_t *flash =
        (const ukhas_config_t *)config_flash_addr(slot);
    if (!config_is_valid(flash)) {
        return false;
    }
    memcpy(out, flash, sizeof(*out));
    return true;
}

void config_init(void)
{
    const ukhas_config_t *slot0 =
        (const ukhas_config_t *)config_flash_addr(0);
    const ukhas_config_t *slot1 =
        (const ukhas_config_t *)config_flash_addr(1);
    bool valid0 = config_is_valid(slot0);
    bool valid1 = config_is_valid(slot1);

    if (valid0 || valid1) {
        if (valid0 && (!valid1 || slot0->seq >= slot1->seq)) {
            memcpy(&config, slot0, sizeof(config));
            active_slot = 0;
        } else {
            memcpy(&config, slot1, sizeof(config));
            active_slot = 1;
        }
        return;
    }

    /* Migrate the legacy single-slot config at 0x0801F800 (slot B page). */
    const ukhas_config_v1_t *legacy =
        (const ukhas_config_v1_t *)UKHAS_CONFIG_SLOT_B_ADDR;
    if (legacy_is_valid(legacy)) {
        config_defaults(&config);
        config.broker_port = legacy->broker_port;
        memcpy(config.broker_host, legacy->broker_host,
               sizeof(config.broker_host));
        memcpy(config.mqtt_user, legacy->mqtt_user, sizeof(config.mqtt_user));
        memcpy(config.mqtt_pass, legacy->mqtt_pass, sizeof(config.mqtt_pass));
        memcpy(config.origin, legacy->origin, sizeof(config.origin));
        memcpy(config.wifi_ssid, legacy->wifi_ssid, sizeof(config.wifi_ssid));
        memcpy(config.wifi_pass, legacy->wifi_pass, sizeof(config.wifi_pass));
        if (!valid_node_id(config.origin)) {
            strcpy(config.origin, "CHANGEME");
        }
        config.seq = 1u;
        config.crc32 = crc32_calc((const uint8_t *)&config,
                                  offsetof(ukhas_config_t, crc32));
        if (flash_write_page(UKHAS_CONFIG_FLASH_ADDR,
                             (const uint8_t *)&config, sizeof(config))) {
            active_slot = 0;
            return;
        }
        /* If writing failed, slot B still holds the valid legacy config. */
    }

    config_defaults(&config);
    config.seq = 1u;
    active_slot = 1u;
}

const ukhas_config_t *config_get(void)
{
    return &config;
}

ukhas_config_t *config_get_mut(void)
{
    return &config;
}

bool config_save(void)
{
    uint8_t next_slot = (uint8_t)((active_slot + 1u) % UKHAS_CONFIG_SLOT_COUNT);
    uint32_t addr = config_flash_addr(next_slot);

    config.magic = UKHAS_CONFIG_MAGIC;
    config.version = UKHAS_CONFIG_VERSION;
    config.seq++;
    if (config.seq == 0) {
        config.seq = 1;
    }
    config.crc32 = crc32_calc((const uint8_t *)&config,
                              offsetof(ukhas_config_t, crc32));

    if (!flash_write_page(addr, (const uint8_t *)&config, sizeof(config))) {
        return false;
    }
    if (!load_new_slot(next_slot, &config)) {
        return false;
    }
    active_slot = next_slot;
    return true;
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
    if (!valid_node_id(origin)) {
        return false;
    }
    memset(config.origin, 0, sizeof(config.origin));
    memcpy(config.origin, origin, strlen(origin));
    return config_save();
}

bool config_set_ntp(const char *host)
{
    size_t len = strlen(host);
    if (len == 0 || len > UKHAS_CFG_NTP_MAX) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if ((unsigned char)host[i] <= 0x20u ||
            (unsigned char)host[i] >= 0x7Fu) {
            return false;
        }
    }
    memset(config.ntp_host, 0, sizeof(config.ntp_host));
    memcpy(config.ntp_host, host, len);
    return config_save();
}

bool config_set_sensor(bool enabled, uint16_t interval_s)
{
    if (interval_s == 0) {
        return false;
    }
    config.sensor_enabled = enabled ? 1u : 0u;
    config.sensor_interval_s = interval_s;
    return config_save();
}

bool config_clear(void)
{
    config_defaults(&config);
    return config_save();
}

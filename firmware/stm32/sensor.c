#include "ch.h"
#include "hal.h"
#include "config.h"
#include "htu21.h"
#include "sensor.h"
#include "link.h"
#include "link_protocol.h"

#include <string.h>

static THD_WORKING_AREA(waSensorThread, 768);

static mutex_t sensor_mutex;
static bool mutex_ready;
static char next_sequence = 'a';
static uint32_t packets_queued;
static uint32_t packets_failed;

static void sensor_lock(void)
{
    if (!mutex_ready) {
        chMtxObjectInit(&sensor_mutex);
        mutex_ready = true;
    }
    chMtxLock(&sensor_mutex);
}

static void sensor_unlock(void)
{
    chMtxUnlock(&sensor_mutex);
}

static bool valid_node_id(const char *id)
{
    size_t len = strlen(id);
    if (len == 0 || len > 16) {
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

static bool append_char(char **pp, char *end, char c)
{
    if (*pp >= end) {
        return false;
    }
    *(*pp)++ = c;
    return true;
}

static bool append_str(char **pp, char *end, const char *s)
{
    while (*s) {
        if (!append_char(pp, end, *s++)) {
            return false;
        }
    }
    return true;
}

static bool append_uint(char **pp, char *end, uint32_t value, uint8_t width)
{
    char tmp[10];
    uint8_t n = 0;
    do {
        tmp[n++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0 && n < sizeof(tmp));
    while (n < width && n < sizeof(tmp)) {
        tmp[n++] = '0';
    }
    while (n > 0) {
        if (!append_char(pp, end, tmp[--n])) {
            return false;
        }
    }
    return true;
}

static bool build_packet(char seq, int16_t temp_c_x100, uint16_t humidity_x100,
                         char *out, size_t out_size)
{
    const ukhas_config_t *cfg = config_get();
    if (!valid_node_id(cfg->origin) || out_size < 2) {
        return false;
    }

    char *p = out;
    char *end = out + out_size - 1u;

    int32_t temp = temp_c_x100;
    const char *sign = "";
    if (temp < 0) {
        sign = "-";
        temp = -temp;
    }

    bool ok = append_char(&p, end, '0') &&
              append_char(&p, end, seq) &&
              append_char(&p, end, 'T') &&
              append_str(&p, end, sign) &&
              append_uint(&p, end, (uint32_t)(temp / 100), 1) &&
              append_char(&p, end, '.') &&
              append_uint(&p, end, (uint32_t)(temp % 100), 2) &&
              append_char(&p, end, 'H') &&
              append_uint(&p, end, humidity_x100 / 100u, 1) &&
              append_char(&p, end, '.') &&
              append_uint(&p, end, humidity_x100 % 100u, 2) &&
              append_char(&p, end, '[') &&
              append_str(&p, end, cfg->origin) &&
              append_char(&p, end, ']');
    if (!ok) {
        return false;
    }
    *p = '\0';
    size_t len = (size_t)(p - out);
    return len > 0 && len <= UKHAS_UPLOAD_DATA_MAX;
}

static void advance_sequence(void)
{
    if (next_sequence == 'z') {
        next_sequence = 'b';
    } else {
        next_sequence++;
    }
}

static THD_FUNCTION(sensor_thread, arg)
{
    (void)arg;
    chRegSetThreadName("sensor");

    /* Initial read updates diagnostics (and fault state for the status LED). */
    (void)htu21_read(NULL, NULL);

    systime_t last_send = chVTGetSystemTime();
    while (true) {
        chThdSleepMilliseconds(1000);
        const ukhas_config_t *cfg = config_get();
        if (!cfg->sensor_enabled) {
            last_send = chVTGetSystemTime();
            continue;
        }
        uint32_t interval_ms = (uint32_t)cfg->sensor_interval_s * 1000u;
        if (chVTTimeElapsedSinceX(last_send) >= TIME_MS2I(interval_ms)) {
            sensor_send_now(NULL, 0);
            last_send = chVTGetSystemTime();
        }
    }
}

void sensor_start(void)
{
    sensor_lock();
    sensor_unlock();
    chThdCreateStatic(waSensorThread, sizeof(waSensorThread), NORMALPRIO,
                      sensor_thread, NULL);
}

bool sensor_send_now(char *packet_out, size_t packet_out_size)
{
    sensor_lock();

    int16_t temp_x100 = 0;
    uint16_t humidity_x100 = 0;
    if (!htu21_read(&temp_x100, &humidity_x100)) {
        packets_failed++;
        sensor_unlock();
        return false;
    }

    char packet[UKHAS_UPLOAD_DATA_MAX + 1];
    if (!build_packet(next_sequence, temp_x100, humidity_x100,
                      packet, sizeof(packet))) {
        packets_failed++;
        sensor_unlock();
        return false;
    }

    size_t len = strlen(packet);
    if (!link_request_upload((const uint8_t *)packet, (uint8_t)len, 0, 0)) {
        packets_failed++;
        sensor_unlock();
        return false;
    }

    packets_queued++;
    advance_sequence();
    if (packet_out != NULL && packet_out_size > 0) {
        size_t copy_len = len;
        if (copy_len >= packet_out_size) {
            copy_len = packet_out_size - 1;
        }
        memcpy(packet_out, packet, copy_len);
        packet_out[copy_len] = '\0';
    }
    sensor_unlock();
    return true;
}

void sensor_get_status(sensor_status_t *out)
{
    sensor_lock();
    out->next_sequence = next_sequence;
    out->packets_queued = packets_queued;
    out->packets_failed = packets_failed;
    sensor_unlock();
}

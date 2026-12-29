#ifndef UKHAS_STM32_SENSOR_H
#define UKHAS_STM32_SENSOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SENSOR_INTERVAL_MS 180000u

typedef struct {
    char next_sequence;
    uint32_t packets_queued;
    uint32_t packets_failed;
} sensor_status_t;

void sensor_start(void);
bool sensor_send_now(char *packet_out, size_t packet_out_size);
void sensor_get_status(sensor_status_t *out);

#endif /* UKHAS_STM32_SENSOR_H */

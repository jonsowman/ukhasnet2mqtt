#ifndef UKHAS_STM32_HTU21_H
#define UKHAS_STM32_HTU21_H

#include <stdbool.h>
#include <stdint.h>

#define HTU21_ADDR            0x40u
/* No-hold-master commands: issue command, wait conversion, then read data. */
#define HTU21_CMD_TEMP        0xF3u
#define HTU21_CMD_HUMIDITY    0xF5u
#define HTU21_CMD_RESET       0xFEu

enum htu21_error {
    HTU21_OK = 0,
    HTU21_ERR_BUS = 1,
    HTU21_ERR_TIMEOUT = 2,
    HTU21_ERR_CRC = 3,
    HTU21_ERR_DIAG_OPEN = 4,
    HTU21_ERR_DIAG_SHORT = 5,
};

typedef struct {
    bool initialized;
    bool present;
    bool last_read_ok;
    bool diagnostic_fault;
    int16_t temp_c_x100;
    uint16_t humidity_x100;
    uint16_t raw_temp;
    uint16_t raw_humidity;
    uint8_t temp_bytes[3];
    uint8_t humidity_bytes[3];
    uint8_t user_reg;
    bool user_reg_ok;
    uint32_t reads_ok;
    uint32_t reads_failed;
    uint8_t last_error;
} htu21_status_t;

void htu21_init(void);
bool htu21_read(int16_t *temp_c_x100, uint16_t *humidity_x100);
bool htu21_set_heater(bool on);
void htu21_get_status(htu21_status_t *out);

#endif /* UKHAS_STM32_HTU21_H */

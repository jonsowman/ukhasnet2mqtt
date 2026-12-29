#include "ch.h"
#include "hal.h"
#include "htu21.h"

#include <string.h>

/*
 * I2C2 timing from the legacy dongle firmware: 48 MHz PCLK, 100 kHz-ish SCL
 * (PRESC=11, SCLDEL=4, SDADEL=2, SCLH=15, SCLL=19).
 */
static const I2CConfig htu_i2c_cfg = {
    STM32_TIMINGR_PRESC(11U) |
        STM32_TIMINGR_SCLDEL(4U) | STM32_TIMINGR_SDADEL(2U) |
        STM32_TIMINGR_SCLH(15U) | STM32_TIMINGR_SCLL(19U),
    0,
    0
};

static mutex_t htu_mutex;
static bool mutex_ready;
static bool i2c_ready;
static bool present;
static bool initialized;
static bool last_read_ok;
static int16_t last_temp_c_x100;
static uint16_t last_humidity_x100;
static uint32_t reads_ok;
static uint32_t reads_failed;
static uint8_t last_error;

static uint8_t htu_crc8(const uint8_t *data, uint8_t len)
{
    uint8_t crc = 0;
    for (uint8_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (uint8_t bit = 0; bit < 8; bit++) {
            if (crc & 0x80u) {
                crc = (uint8_t)((crc << 1) ^ 0x31u);
            } else {
                crc = (uint8_t)(crc << 1);
            }
        }
    }
    return crc;
}

static void htu_lock(void)
{
    if (!mutex_ready) {
        chMtxObjectInit(&htu_mutex);
        mutex_ready = true;
    }
    chMtxLock(&htu_mutex);
}

static void htu_unlock(void)
{
    chMtxUnlock(&htu_mutex);
}

static void htu_recover_locked(void)
{
    i2cStop(&I2CD2);
    i2cStart(&I2CD2, &htu_i2c_cfg);
    chThdSleepMilliseconds(5);
}

static uint8_t htu_send_cmd_locked(uint8_t cmd)
{
    msg_t res = i2cMasterTransmitTimeout(&I2CD2, HTU21_ADDR, &cmd, 1,
                                         NULL, 0, MS2ST(100));
    if (res == MSG_OK) {
        return HTU21_OK;
    }
    uint8_t err = (res == MSG_TIMEOUT) ? HTU21_ERR_TIMEOUT : HTU21_ERR_BUS;
    htu_recover_locked();
    return err;
}

static uint8_t htu_measure_locked(uint8_t cmd, uint32_t wait_ms,
                                  uint16_t *raw_out)
{
    uint8_t err = htu_send_cmd_locked(cmd);
    if (err != HTU21_OK) {
        return err;
    }

    chThdSleepMilliseconds(wait_ms);

    uint8_t buf[3] = {0, 0, 0};
    msg_t res = i2cMasterReceiveTimeout(&I2CD2, HTU21_ADDR, buf, 3,
                                        MS2ST(100));
    if (res != MSG_OK) {
        err = (res == MSG_TIMEOUT) ? HTU21_ERR_TIMEOUT : HTU21_ERR_BUS;
        htu_recover_locked();
        return err;
    }
    if (htu_crc8(buf, 2) != buf[2]) {
        return HTU21_ERR_CRC;
    }

    *raw_out = (uint16_t)((((uint16_t)buf[0] << 8) | buf[1]) & 0xFFFCu);
    return HTU21_OK;
}

void htu21_init(void)
{
    htu_lock();
    if (!i2c_ready) {
        i2cStart(&I2CD2, &htu_i2c_cfg);
        i2c_ready = true;
    }
    initialized = true;

    uint8_t err = htu_send_cmd_locked(HTU21_CMD_RESET);
    if (err == HTU21_OK) {
        present = true;
        chThdSleepMilliseconds(50);
    } else {
        present = false;
        last_error = err;
    }
    htu_unlock();
}

bool htu21_read(int16_t *temp_c_x100, uint16_t *humidity_x100)
{
    htu_lock();
    if (!i2c_ready) {
        last_read_ok = false;
        last_error = HTU21_ERR_BUS;
        reads_failed++;
        htu_unlock();
        return false;
    }

    uint16_t raw_temp = 0;
    uint8_t err = htu_measure_locked(HTU21_CMD_TEMP, 55, &raw_temp);
    if (err == HTU21_OK) {
        uint16_t raw_rh = 0;
        err = htu_measure_locked(HTU21_CMD_HUMIDITY, 20, &raw_rh);
        if (err == HTU21_OK) {
            int32_t temp_term =
                ((int32_t)raw_temp * 17572 + 32768) / 65536;
            int32_t temp = temp_term - 4685;
            int32_t rh_term =
                ((int32_t)raw_rh * 12500 + 32768) / 65536;
            int32_t rh = rh_term - 600;
            if (rh < 0) {
                rh = 0;
            } else if (rh > 10000) {
                rh = 10000;
            }

            last_temp_c_x100 = (int16_t)temp;
            last_humidity_x100 = (uint16_t)rh;
            last_read_ok = true;
            present = true;
            last_error = HTU21_OK;
            reads_ok++;
            if (temp_c_x100 != NULL) {
                *temp_c_x100 = last_temp_c_x100;
            }
            if (humidity_x100 != NULL) {
                *humidity_x100 = last_humidity_x100;
            }
            htu_unlock();
            return true;
        }
    }

    last_read_ok = false;
    present = false;
    last_error = err;
    reads_failed++;
    htu_unlock();
    return false;
}

void htu21_get_status(htu21_status_t *out)
{
    htu_lock();
    out->initialized = initialized;
    out->present = present;
    out->last_read_ok = last_read_ok;
    out->temp_c_x100 = last_temp_c_x100;
    out->humidity_x100 = last_humidity_x100;
    out->reads_ok = reads_ok;
    out->reads_failed = reads_failed;
    out->last_error = last_error;
    htu_unlock();
}

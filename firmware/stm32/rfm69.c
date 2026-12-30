#include "ch.h"
#include "hal.h"
#include "rfm69.h"

#include <string.h>

#define RFM_MAX_SPI_BURST  65u

static const SPIConfig rfm_spicfg = {
    .circular = false,
    .slave = false,
    .data_cb = NULL,
    .error_cb = NULL,
    .ssport = GPIOB,
    .sspad = GPIOB_RFM_SS,
    .cr1 = SPI_CR1_BR_2,
    .cr2 = SPI_CR2_DS_2 | SPI_CR2_DS_1 | SPI_CR2_DS_0
};

typedef struct {
    uint8_t reg;
    uint8_t val;
} rfm_cfg_pair_t;

/*
 * UKHASnet 869.5 MHz receive configuration, derived from the original dongle
 * firmware: FSK, 2000 bps, 12 kHz deviation, 128 kHz RX bandwidth, sync 0x2D
 * 0xAA, variable-length packets, CRC on, address filtering off.
 *
 * The radio is receive-only. PA0/PA1/PA2 are explicitly disabled and the
 * driver never enters TX mode.
 */
static const rfm_cfg_pair_t rfm_config[] = {
    { RFM69_REG_OPMODE,           RFM69_MODE_RX },
    { RFM69_REG_DATA_MODUL,       0x00u }, /* packet, FSK, shaping 00 */
    { RFM69_REG_BITRATE_MSB,      0x3Eu }, /* 2000 bps */
    { RFM69_REG_BITRATE_LSB,      0x80u },
    { RFM69_REG_FDEV_MSB,         0x00u }, /* 12000 Hz deviation */
    { RFM69_REG_FDEV_LSB,         0xC5u },
    { RFM69_REG_FRF_MSB,          0xD9u }, /* 869.5 MHz */
    { RFM69_REG_FRF_MID,          0x60u },
    { RFM69_REG_FRF_LSB,          0x12u },
    { RFM69_REG_AFC_CTRL,         0x00u },
    { RFM69_REG_PA_LEVEL,         0x00u }, /* receive-only: all PAs off */
    { RFM69_REG_OCP,              0x0Fu }, /* OCP off */
    { RFM69_REG_LNA,              0x00u }, /* 50 ohm input */
    { RFM69_REG_RX_BW,            0x42u }, /* 128 kHz RX bandwidth */
    { RFM69_REG_AFC_FEI,          0x0Cu }, /* auto AFC on, clear after packet */
    { RFM69_REG_DIO_MAPPING1,     0x40u }, /* DIO0 = RxReady */
    { RFM69_REG_DIO_MAPPING2,     0x07u }, /* CLKOUT off */
    { RFM69_REG_SYNC_CONFIG,      0x88u }, /* sync on, 2 bytes, tol 0 */
    { RFM69_REG_SYNC_VALUE1,      0x2Du },
    { RFM69_REG_SYNC_VALUE2,      0xAAu },
    { RFM69_REG_PACKET_CONFIG1,   0x90u }, /* variable, CRC on, no address */
    { RFM69_REG_PAYLOAD_LENGTH,   RFM69_FIFO_SIZE },
    { RFM69_REG_FIFO_THRESHOLD,   0x85u },
    { RFM69_REG_PACKET_CONFIG2,   0x12u }, /* auto RX restart, delay 2 bits */
    { RFM69_REG_TEST_DAGC,        0x30u }  /* improved low beta 0 */
};

static mutex_t rfm_mutex;
static bool mutex_initialized;
static bool spi_started;

static bool initialized;
static bool present;
static uint8_t version;
static uint32_t init_count;
static uint32_t init_failures;
static uint32_t resets;
static uint32_t rx_packets;
static uint32_t rx_crc_errors;
static uint32_t rx_length_errors;
static uint32_t rx_fifo_overruns;
static uint32_t rx_recoveries;
static uint8_t last_packet_len;
static int16_t last_rssi_dbm;

static void rfm_lock(void)
{
    if (!mutex_initialized) {
        chMtxObjectInit(&rfm_mutex);
        mutex_initialized = true;
    }
    chMtxLock(&rfm_mutex);
}

static void rfm_unlock(void)
{
    chMtxUnlock(&rfm_mutex);
}

static void rfm_spi_start(void)
{
    if (!spi_started) {
        spiStart(&SPID1, &rfm_spicfg);
        spi_started = true;
    }
}

static uint8_t rfm_read_reg_unlocked(uint8_t reg)
{
    uint8_t tx[2] = {(uint8_t)(reg & 0x7Fu), 0u};
    uint8_t rx[2] = {0u, 0u};

    spiSelect(&SPID1);
    spiExchange(&SPID1, 2, tx, rx);
    spiUnselect(&SPID1);
    return rx[1];
}

static void rfm_write_reg_unlocked(uint8_t reg, uint8_t val)
{
    uint8_t tx[2] = {(uint8_t)(reg | RFM69_SPI_WRITE_MASK), val};
    uint8_t rx[2];

    spiSelect(&SPID1);
    spiExchange(&SPID1, 2, tx, rx);
    spiUnselect(&SPID1);
}

uint8_t rfm69_read_reg(uint8_t reg)
{
    if (!spi_started) {
        return 0;
    }
    rfm_lock();
    uint8_t val = rfm_read_reg_unlocked(reg);
    rfm_unlock();
    return val;
}

void rfm69_write_reg(uint8_t reg, uint8_t val)
{
    if (!spi_started) {
        return;
    }
    rfm_lock();
    rfm_write_reg_unlocked(reg, val);
    rfm_unlock();
}

static void rfm_read_burst_unlocked(uint8_t reg, uint8_t *out, uint8_t len)
{
    if (len == 0) {
        return;
    }
    uint8_t cmd = (uint8_t)(reg & 0x7Fu);
    spiSelect(&SPID1);
    spiSend(&SPID1, 1, &cmd);
    spiReceive(&SPID1, len, out);
    spiUnselect(&SPID1);
}

static void rfm_write_burst_unlocked(uint8_t reg, const uint8_t *data,
                                     uint8_t len)
{
    if (len == 0) {
        return;
    }
    uint8_t cmd = (uint8_t)(reg | RFM69_SPI_WRITE_MASK);
    spiSelect(&SPID1);
    spiSend(&SPID1, 1, &cmd);
    spiSend(&SPID1, len, data);
    spiUnselect(&SPID1);
}

static void rfm_set_mode_unlocked(uint8_t mode)
{
    uint8_t opmode = rfm_read_reg_unlocked(RFM69_REG_OPMODE);
    rfm_write_reg_unlocked(RFM69_REG_OPMODE,
                           (uint8_t)((opmode & 0xE3u) | mode));
}

void rfm69_read_burst(uint8_t reg, uint8_t *out, uint8_t len)
{
    if (!spi_started || out == NULL || len == 0) {
        return;
    }
    if (len > RFM69_FIFO_SIZE) {
        len = RFM69_FIFO_SIZE;
    }

    rfm_lock();
    rfm_read_burst_unlocked(reg, out, len);
    rfm_unlock();
}

void rfm69_write_burst(uint8_t reg, const uint8_t *data, uint8_t len)
{
    if (!spi_started || data == NULL || len == 0) {
        return;
    }
    if (len > RFM69_FIFO_SIZE) {
        len = RFM69_FIFO_SIZE;
    }

    rfm_lock();
    rfm_write_burst_unlocked(reg, data, len);
    rfm_unlock();
}

static void rfm_hw_reset(void)
{
    palSetPad(GPIOA, GPIOA_RFM_RST);
    chThdSleepMilliseconds(1);
    palClearPad(GPIOA, GPIOA_RFM_RST);
    chThdSleepMilliseconds(100);
    resets++;
}

void rfm69_reset(void)
{
    rfm_lock();
    rfm_spi_start();
    rfm_hw_reset();
    rfm_unlock();
}

bool rfm69_init(void)
{
    rfm_lock();
    rfm_spi_start();
    rfm_hw_reset();

    for (size_t i = 0; i < sizeof(rfm_config) / sizeof(rfm_config[0]); i++) {
        rfm_write_reg_unlocked(rfm_config[i].reg, rfm_config[i].val);
    }

    /* Re-assert RX mode after writing the configuration table. */
    rfm_set_mode_unlocked(RFM69_MODE_RX);
    uint8_t ver = rfm_read_reg_unlocked(RFM69_REG_VERSION);
    rfm_unlock();

    version = ver;
    present = (ver == RFM69_VERSION_EXPECTED);
    initialized = present;
    init_count++;
    if (!present) {
        init_failures++;
    }
    return present;
}

bool rfm69_poll_packet(rfm69_packet_t *out)
{
    if (out == NULL || !spi_started) {
        return false;
    }

    rfm_lock();
    uint8_t flags2 = rfm_read_reg_unlocked(RFM69_REG_IRQ_FLAGS2);
    if (!(flags2 & RFM69_IRQFLAGS2_PAYLOADREADY)) {
        if (flags2 & RFM69_IRQFLAGS2_FIFOOVERRUN) {
            rx_fifo_overruns++;
        }
        rfm_unlock();
        return false;
    }
    if (flags2 & RFM69_IRQFLAGS2_FIFOOVERRUN) {
        rx_fifo_overruns++;
    }

    uint8_t len = rfm_read_reg_unlocked(RFM69_REG_FIFO);
    bool crc_ok = (flags2 & RFM69_IRQFLAGS2_CRCOK) != 0;
    if (len > RFM69_FIFO_SIZE) {
        len = RFM69_FIFO_SIZE;
        rx_length_errors++;
    }
    rfm_read_burst_unlocked(RFM69_REG_FIFO, out->data, len);
    uint8_t rssi_raw = rfm_read_reg_unlocked(RFM69_REG_RSSI_VALUE);

    /* Reading the FIFO empty clears PayloadReady/CrcOk, and forcing the
     * RxRestart bit avoids the RFM69 RX deadlock where AutoRxRestart
     * leaves the receiver waiting forever for a FIFO clear. Do NOT bounce
     * through standby here: that also left the receiver deaf on hardware. */
    uint8_t pktcfg2 = rfm_read_reg_unlocked(RFM69_REG_PACKET_CONFIG2);
    rfm_write_reg_unlocked(RFM69_REG_PACKET_CONFIG2,
                           (uint8_t)(pktcfg2 | RFM69_PACKET_CONFIG2_RXRESTART));
    rx_packets++;
    if (!crc_ok) {
        rx_crc_errors++;
    }
    last_packet_len = len;
    last_rssi_dbm = -(int16_t)(rssi_raw / 2u);
    rfm_unlock();

    out->len = len;
    out->rssi_dbm = last_rssi_dbm;
    out->crc_ok = crc_ok;
    return true;
}

bool rfm69_health_check(void)
{
    if (!spi_started) {
        return false;
    }
    rfm_lock();
    uint8_t ver = rfm_read_reg_unlocked(RFM69_REG_VERSION);
    uint8_t opmode = rfm_read_reg_unlocked(RFM69_REG_OPMODE);
    rfm_unlock();

    if (ver == RFM69_VERSION_EXPECTED &&
        (opmode & 0x1Cu) == RFM69_MODE_RX) {
        return true;
    }

    rx_recoveries++;
    return rfm69_init();
}

bool rfm69_present(void)
{
    return present;
}

uint8_t rfm69_version(void)
{
    return version;
}

void rfm69_get_status(rfm69_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->initialized = initialized;
    out->present = present;
    out->version = version;
    out->rssi_dbm = 0;
    out->init_count = init_count;
    out->init_failures = init_failures;
    out->resets = resets;
    out->rx_packets = rx_packets;
    out->rx_crc_errors = rx_crc_errors;
    out->rx_length_errors = rx_length_errors;
    out->rx_fifo_overruns = rx_fifo_overruns;
    out->rx_recoveries = rx_recoveries;
    out->last_packet_len = last_packet_len;
    out->last_rssi_dbm = last_rssi_dbm;

    if (!spi_started) {
        return;
    }

    rfm_lock();
    out->opmode = rfm_read_reg_unlocked(RFM69_REG_OPMODE);
    out->irq_flags1 = rfm_read_reg_unlocked(RFM69_REG_IRQ_FLAGS1);
    out->irq_flags2 = rfm_read_reg_unlocked(RFM69_REG_IRQ_FLAGS2);
    out->rssi_raw = rfm_read_reg_unlocked(RFM69_REG_RSSI_VALUE);
    out->rssi_dbm = -(int16_t)(out->rssi_raw / 2u);
    rfm_unlock();
}

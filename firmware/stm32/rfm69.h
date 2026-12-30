#ifndef UKHAS_STM32_RFM69_H
#define UKHAS_STM32_RFM69_H

#include <stdbool.h>
#include <stdint.h>

/* RFM69 registers used by the driver and shell diagnostics. */
#define RFM69_REG_FIFO              0x00u
#define RFM69_REG_OPMODE            0x01u
#define RFM69_REG_DATA_MODUL        0x02u
#define RFM69_REG_BITRATE_MSB       0x03u
#define RFM69_REG_BITRATE_LSB       0x04u
#define RFM69_REG_FDEV_MSB          0x05u
#define RFM69_REG_FDEV_LSB          0x06u
#define RFM69_REG_FRF_MSB           0x07u
#define RFM69_REG_FRF_MID           0x08u
#define RFM69_REG_FRF_LSB           0x09u
#define RFM69_REG_AFC_CTRL          0x0Bu
#define RFM69_REG_VERSION           0x10u
#define RFM69_REG_PA_LEVEL          0x11u
#define RFM69_REG_PA_RAMP           0x12u
#define RFM69_REG_OCP               0x13u
#define RFM69_REG_LNA               0x18u
#define RFM69_REG_RX_BW             0x19u
#define RFM69_REG_AFC_FEI           0x1Eu
#define RFM69_REG_RSSI_VALUE        0x24u
#define RFM69_REG_DIO_MAPPING1      0x25u
#define RFM69_REG_DIO_MAPPING2      0x26u
#define RFM69_REG_IRQ_FLAGS1        0x27u
#define RFM69_REG_IRQ_FLAGS2        0x28u
#define RFM69_REG_SYNC_CONFIG       0x2Eu
#define RFM69_REG_SYNC_VALUE1       0x2Fu
#define RFM69_REG_SYNC_VALUE2       0x30u
#define RFM69_REG_PACKET_CONFIG1    0x37u
#define RFM69_REG_PAYLOAD_LENGTH    0x38u
#define RFM69_REG_FIFO_THRESHOLD    0x3Cu
#define RFM69_REG_PACKET_CONFIG2    0x3Du
#define RFM69_PACKET_CONFIG2_RXRESTART 0x04u
#define RFM69_REG_TEST_DAGC         0x6Fu

#define RFM69_VERSION_EXPECTED      0x24u

#define RFM69_MODE_SLEEP            0x00u
#define RFM69_MODE_STANDBY          0x04u
#define RFM69_MODE_RX               0x10u

#define RFM69_SPI_WRITE_MASK        0x80u
#define RFM69_FIFO_SIZE             64u

#define RFM69_IRQFLAGS2_PAYLOADREADY 0x04u
#define RFM69_IRQFLAGS2_CRCOK        0x02u
#define RFM69_IRQFLAGS2_FIFOOVERRUN  0x10u

typedef struct {
    uint8_t data[RFM69_FIFO_SIZE];
    uint8_t len;
    int16_t rssi_dbm;
    bool crc_ok;
} rfm69_packet_t;

typedef struct {
    bool initialized;
    bool present;
    uint8_t version;
    uint8_t opmode;
    uint8_t irq_flags1;
    uint8_t irq_flags2;
    uint8_t rssi_raw;
    int16_t rssi_dbm;
    uint32_t init_count;
    uint32_t init_failures;
    uint32_t resets;
    uint32_t rx_packets;
    uint32_t rx_crc_errors;
    uint32_t rx_length_errors;
    uint32_t rx_fifo_overruns;
    uint32_t rx_recoveries;
    uint8_t last_packet_len;
    int16_t last_rssi_dbm;
} rfm69_status_t;

/* Starts SPI1 once, resets the radio and applies the UKHASnet RX config. */
bool rfm69_init(void);

/* Hardware reset pulse on PA15 (does not reconfigure the radio). */
void rfm69_reset(void);

/* Polls PAYLOADREADY; if a packet is waiting, reads and clears it. */
bool rfm69_poll_packet(rfm69_packet_t *out);

/* Verifies radio identity/RX mode and reinitialises it if needed. */
bool rfm69_health_check(void);

uint8_t rfm69_read_reg(uint8_t reg);
void rfm69_write_reg(uint8_t reg, uint8_t val);
void rfm69_read_burst(uint8_t reg, uint8_t *out, uint8_t len);
void rfm69_write_burst(uint8_t reg, const uint8_t *data, uint8_t len);
bool rfm69_present(void);
uint8_t rfm69_version(void);
void rfm69_get_status(rfm69_status_t *out);

#endif /* UKHAS_STM32_RFM69_H */

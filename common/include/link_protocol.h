#ifndef UKHAS_ESP8266_LINK_PROTOCOL_H
#define UKHAS_ESP8266_LINK_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * STM32 <-> ESP8266 framed UART protocol.
 *
 * Wire format:
 *   0x00 | COBS(type:u8 | seq:u8 | flags:u8 | payload[0..128] | crc16:le) | 0x00
 *
 * CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, no xorout)
 * covers type, seq, flags and payload.
 */

#define UKHAS_LINK_PROTOCOL_VERSION 2u
#define UKHAS_LINK_MAX_PAYLOAD      192u
#define UKHAS_LINK_HEADER_LEN       3u
#define UKHAS_LINK_CRC_LEN          2u
#define UKHAS_LINK_MAX_DECODED      (UKHAS_LINK_HEADER_LEN + UKHAS_LINK_MAX_PAYLOAD + UKHAS_LINK_CRC_LEN)
#define UKHAS_LINK_MAX_ENCODED      (UKHAS_LINK_MAX_DECODED + (UKHAS_LINK_MAX_DECODED / 254u) + 1u)
#define UKHAS_LINK_MAX_WIRE         (UKHAS_LINK_MAX_ENCODED + 2u)
#define UKHAS_LINK_DELIMITER        0x00u

#define UKHAS_WIFI_SSID_MAX        32u
#define UKHAS_WIFI_PASS_MAX        64u
#define UKHAS_MQTT_HOST_MAX        64u
#define UKHAS_MQTT_USER_MAX        32u
#define UKHAS_MQTT_PASS_MAX        32u
#define UKHAS_MQTT_ORIGIN_MAX      32u
#define UKHAS_NTP_HOST_MAX         64u
#define UKHAS_UPLOAD_DATA_MAX      64u

/* Message types */
enum ukhas_link_msg_type {
    UKHAS_MSG_READY         = 0x01,
    UKHAS_MSG_ACK           = 0x02,
    UKHAS_MSG_PING          = 0x10,
    UKHAS_MSG_PONG          = 0x11,
    UKHAS_MSG_WIFI_SET      = 0x20,
    UKHAS_MSG_WIFI_STATE    = 0x21,
    UKHAS_MSG_MQTT_SET      = 0x22,
    UKHAS_MSG_MQTT_STATE    = 0x23,
    UKHAS_MSG_NTP_SET       = 0x24,
    UKHAS_MSG_NET_STATUS    = 0x25,
    UKHAS_MSG_UPLOAD        = 0x30,
    UKHAS_MSG_UPLOAD_RESULT = 0x31,
};

enum ukhas_wifi_state {
    UKHAS_WIFI_IDLE         = 0,
    UKHAS_WIFI_CONNECTING   = 1,
    UKHAS_WIFI_CONNECTED    = 2,
    UKHAS_WIFI_GOT_IP       = 3,
    UKHAS_WIFI_DISCONNECTED = 4,
};

enum ukhas_mqtt_state {
    UKHAS_MQTT_IDLE         = 0,
    UKHAS_MQTT_CONNECTING   = 1,
    UKHAS_MQTT_CONNECTED    = 2,
    UKHAS_MQTT_DISCONNECTED = 3,
    UKHAS_MQTT_ERROR        = 4,
};

enum ukhas_upload_status {
    UKHAS_UPLOAD_OK          = 0,
    UKHAS_UPLOAD_NOT_READY   = 1,
    UKHAS_UPLOAD_FAILED      = 2,
    UKHAS_UPLOAD_INVALID     = 3,
    UKHAS_UPLOAD_BUSY        = 4,
    UKHAS_UPLOAD_TIMEOUT     = 5,
};

enum ukhas_ack_status {
    UKHAS_ACK_OK        = 0,
    UKHAS_ACK_INVALID   = 1,
    UKHAS_ACK_BUSY      = 2,
};

/* Frame flags */
#define UKHAS_LINK_FLAG_EVENT    0x01u
#define UKHAS_LINK_FLAG_RESPONSE 0x02u
#define UKHAS_LINK_FLAG_ERROR    0x04u

typedef struct {
    uint8_t protocol_version;
    uint8_t fw_major;
    uint8_t fw_minor;
    uint8_t fw_patch;
} ukhas_link_ready_payload_t;

/*
 * NET_STATUS payload (17 bytes, little-endian):
 *   time_synced:u8, time_epoch:u32, free_heap:u32,
 *   mqtt_reconnects:u32, mqtt_disconnects:u32
 */
#define UKHAS_NET_STATUS_PAYLOAD_LEN 17u

typedef struct {
    uint8_t type;
    uint8_t seq;
    uint8_t flags;
    uint8_t payload_len;
    uint8_t payload[UKHAS_LINK_MAX_PAYLOAD];
} ukhas_link_frame_t;

typedef struct {
    uint8_t encoded[UKHAS_LINK_MAX_ENCODED];
    size_t len;
    bool overflow;
} ukhas_link_decoder_t;

enum ukhas_link_feed_result {
    UKHAS_LINK_FEED_NONE  = 0,
    UKHAS_LINK_FEED_FRAME = 1,
    UKHAS_LINK_FEED_ERROR = -1,
};

uint16_t ukhas_link_crc16(const uint8_t *data, size_t len);
size_t ukhas_link_encode(const ukhas_link_frame_t *frame, uint8_t *out, size_t out_size);

void ukhas_link_decoder_init(ukhas_link_decoder_t *decoder);
int ukhas_link_decoder_feed(ukhas_link_decoder_t *decoder, uint8_t byte,
                            ukhas_link_frame_t *frame);

static inline uint16_t ukhas_link_get_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t ukhas_link_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline void ukhas_link_put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static inline void ukhas_link_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

#endif /* UKHAS_ESP8266_LINK_PROTOCOL_H */

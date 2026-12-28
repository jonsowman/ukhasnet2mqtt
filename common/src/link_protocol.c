#include <string.h>

#include "link_protocol.h"

uint16_t ukhas_link_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFu;

    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 0x8000u) {
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

static size_t cobs_encode(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap)
{
    if (out_cap == 0) {
        return 0;
    }

    size_t read_index = 0;
    size_t write_index = 1;
    size_t code_index = 0;
    uint8_t code = 1;

    while (read_index < in_len) {
        if (in[read_index] == 0) {
            out[code_index] = code;
            code = 1;
            code_index = write_index;
            if (write_index >= out_cap) {
                return 0;
            }
            write_index++;
            read_index++;
        } else {
            if (write_index >= out_cap) {
                return 0;
            }
            out[write_index++] = in[read_index++];
            code++;
            if (code == 0xFF) {
                out[code_index] = code;
                code = 1;
                code_index = write_index;
                if (write_index >= out_cap) {
                    return 0;
                }
                write_index++;
            }
        }
    }

    if (code_index >= out_cap) {
        return 0;
    }
    out[code_index] = code;
    return write_index;
}

static bool cobs_decode(const uint8_t *in, size_t in_len, uint8_t *out,
                        size_t out_cap, size_t *out_len)
{
    size_t read_index = 0;
    size_t write_index = 0;

    while (read_index < in_len) {
        uint8_t code = in[read_index++];
        if (code == 0) {
            return false;
        }

        for (uint8_t i = 1; i < code; i++) {
            if (read_index >= in_len || write_index >= out_cap) {
                return false;
            }
            out[write_index++] = in[read_index++];
        }

        if (code != 0xFF && read_index < in_len) {
            if (write_index >= out_cap) {
                return false;
            }
            out[write_index++] = 0;
        }
    }

    *out_len = write_index;
    return true;
}

size_t ukhas_link_encode(const ukhas_link_frame_t *frame, uint8_t *out, size_t out_size)
{
    if (frame == NULL || out == NULL || frame->payload_len > UKHAS_LINK_MAX_PAYLOAD) {
        return 0;
    }
    if (out_size < 2) {
        return 0;
    }

    uint8_t decoded[UKHAS_LINK_MAX_DECODED];
    size_t decoded_len = UKHAS_LINK_HEADER_LEN + frame->payload_len + UKHAS_LINK_CRC_LEN;

    decoded[0] = frame->type;
    decoded[1] = frame->seq;
    decoded[2] = frame->flags;
    if (frame->payload_len > 0) {
        memcpy(&decoded[UKHAS_LINK_HEADER_LEN], frame->payload, frame->payload_len);
    }

    uint16_t crc = ukhas_link_crc16(decoded, UKHAS_LINK_HEADER_LEN + frame->payload_len);
    decoded[UKHAS_LINK_HEADER_LEN + frame->payload_len] = (uint8_t)(crc & 0xFFu);
    decoded[UKHAS_LINK_HEADER_LEN + frame->payload_len + 1] = (uint8_t)(crc >> 8);

    out[0] = UKHAS_LINK_DELIMITER;
    size_t encoded_len = cobs_encode(decoded, decoded_len, &out[1], out_size - 2);
    if (encoded_len == 0) {
        return 0;
    }
    out[1 + encoded_len] = UKHAS_LINK_DELIMITER;
    return encoded_len + 2;
}

void ukhas_link_decoder_init(ukhas_link_decoder_t *decoder)
{
    decoder->len = 0;
    decoder->overflow = false;
}

int ukhas_link_decoder_feed(ukhas_link_decoder_t *decoder, uint8_t byte,
                            ukhas_link_frame_t *frame)
{
    if (byte != UKHAS_LINK_DELIMITER) {
        if (decoder->len < sizeof(decoder->encoded)) {
            decoder->encoded[decoder->len++] = byte;
        } else {
            decoder->overflow = true;
        }
        return UKHAS_LINK_FEED_NONE;
    }

    if (decoder->len == 0 && !decoder->overflow) {
        return UKHAS_LINK_FEED_NONE;
    }

    size_t encoded_len = decoder->len;
    bool overflow = decoder->overflow;
    decoder->len = 0;
    decoder->overflow = false;

    if (overflow || encoded_len == 0) {
        return UKHAS_LINK_FEED_ERROR;
    }

    uint8_t decoded[UKHAS_LINK_MAX_DECODED];
    size_t decoded_len = 0;
    if (!cobs_decode(decoder->encoded, encoded_len, decoded, sizeof(decoded), &decoded_len)) {
        return UKHAS_LINK_FEED_ERROR;
    }

    if (decoded_len < UKHAS_LINK_HEADER_LEN + UKHAS_LINK_CRC_LEN ||
        decoded_len > UKHAS_LINK_MAX_DECODED) {
        return UKHAS_LINK_FEED_ERROR;
    }

    size_t body_len = decoded_len - UKHAS_LINK_CRC_LEN;
    uint16_t got_crc = (uint16_t)decoded[body_len] |
                       ((uint16_t)decoded[body_len + 1] << 8);
    uint16_t calc_crc = ukhas_link_crc16(decoded, body_len);
    if (got_crc != calc_crc) {
        return UKHAS_LINK_FEED_ERROR;
    }

    size_t payload_len = body_len - UKHAS_LINK_HEADER_LEN;
    if (payload_len > UKHAS_LINK_MAX_PAYLOAD) {
        return UKHAS_LINK_FEED_ERROR;
    }

    frame->type = decoded[0];
    frame->seq = decoded[1];
    frame->flags = decoded[2];
    frame->payload_len = (uint8_t)payload_len;
    if (payload_len > 0) {
        memcpy(frame->payload, &decoded[UKHAS_LINK_HEADER_LEN], payload_len);
    }
    return UKHAS_LINK_FEED_FRAME;
}

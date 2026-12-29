#ifndef UKHASNET_PACKET_H
#define UKHASNET_PACKET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UKHASNET_PACKET_MAX_LEN    64u
#define UKHASNET_MAX_FIELDS        64u

typedef struct {
    uint8_t code;
    uint8_t value_offset;
    uint8_t value_len;
    uint8_t zombie_value; /* 0 or 1 when code == 'Z' */
} ukhasnet_field_t;

typedef struct {
    uint8_t raw_len;
    uint8_t ttl;
    char sequence;

    uint8_t field_count;
    ukhasnet_field_t fields[UKHASNET_MAX_FIELDS];

    bool has_comment;
    uint8_t comment_offset;
    uint8_t comment_len;

    uint8_t path_offset;
    uint8_t path_len;
    uint8_t origin_offset;
    uint8_t origin_len;

    const char *error;
} ukhasnet_packet_t;

/*
 * Parse a Layer 3 UKHASnet packet (ASCII text beginning with TTL and sequence,
 * ending with [PATH]). Returns true if the packet matches the formal grammar.
 * On failure, out->error describes the reason; out->raw_len is still set.
 */
bool ukhasnet_parse(const uint8_t *raw, uint8_t len, ukhasnet_packet_t *out);

#endif /* UKHASNET_PACKET_H */

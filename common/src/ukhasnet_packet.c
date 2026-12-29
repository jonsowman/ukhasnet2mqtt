#include "ukhasnet_packet.h"

#include <string.h>

static bool is_digit(uint8_t c)
{
    return c >= '0' && c <= '9';
}

static bool is_upper(uint8_t c)
{
    return c >= 'A' && c <= 'Z';
}

static bool is_lower(uint8_t c)
{
    return c >= 'a' && c <= 'z';
}

static bool is_symbol(uint8_t c)
{
    /* Printable ASCII symbols permitted in comments (all except '[' and ']'). */
    return c >= 0x20u && c <= 0x7Eu && c != '[' && c != ']';
}

static bool valid_decimal(const uint8_t *s, uint8_t len)
{
    uint8_t i = 0;
    if (len == 0) {
        return true;
    }
    if (s[i] == '+' || s[i] == '-') {
        i++;
        if (i >= len) {
            return false;
        }
    }
    if (!is_digit(s[i])) {
        return false;
    }
    while (i < len && is_digit(s[i])) {
        i++;
    }
    if (i < len && s[i] == '.') {
        i++;
        if (i >= len || !is_digit(s[i])) {
            return false;
        }
        while (i < len && is_digit(s[i])) {
            i++;
        }
    }
    return i == len;
}

static bool valid_numeric_values(const uint8_t *s, uint8_t len,
                                 uint8_t max_values)
{
    if (len == 0) {
        return true;
    }

    uint8_t count = 1;
    uint8_t start = 0;
    for (uint8_t i = 0; i <= len; i++) {
        if (i == len || s[i] == ',') {
            if (!valid_decimal(s + start, (uint8_t)(i - start))) {
                return false;
            }
            if (i < len) {
                count++;
                if (max_values != 0 && count > max_values) {
                    return false;
                }
            }
            start = (uint8_t)(i + 1);
        }
    }
    return true;
}

static bool is_field_code(uint8_t c)
{
    switch (c) {
    case 'V':
    case 'I':
    case 'T':
    case 'H':
    case 'P':
    case 'X':
    case 'S':
    case 'R':
    case 'W':
    case 'C':
    case 'L':
    case 'Z':
        return true;
    default:
        return false;
    }
}

static bool validate_field(uint8_t code, const uint8_t *values, uint8_t len,
                           uint8_t *zombie_value)
{
    switch (code) {
    case 'W':
        return valid_numeric_values(values, len, 2);
    case 'L':
        return valid_numeric_values(values, len, 3);
    case 'Z':
        if (len != 1 || (values[0] != '0' && values[0] != '1')) {
            return false;
        }
        *zombie_value = (uint8_t)(values[0] == '1' ? 1u : 0u);
        return true;
    default:
        return valid_numeric_values(values, len, 0);
    }
}

static bool parse_path(const uint8_t *raw, uint8_t start, uint8_t len,
                       ukhasnet_packet_t *out)
{
    if (start >= len || raw[start] != '[') {
        out->error = "missing path";
        return false;
    }
    if (raw[len - 1] != ']' || len < (uint8_t)(start + 3)) {
        out->error = "invalid path";
        return false;
    }

    uint8_t path_start = (uint8_t)(start + 1);
    uint8_t path_len = (uint8_t)(len - start - 2);
    if (path_len == 0) {
        out->error = "invalid path";
        return false;
    }

    bool at_node_start = true;
    bool have_origin = false;
    uint8_t node_len = 0;
    for (uint8_t i = 0; i < path_len; i++) {
        uint8_t c = raw[path_start + i];
        if (c == ',') {
            if (at_node_start) {
                out->error = "invalid path";
                return false;
            }
            at_node_start = true;
            node_len = 0;
        } else if (is_upper(c) || is_digit(c)) {
            if (at_node_start) {
                if (!have_origin) {
                    out->origin_offset = (uint8_t)(path_start + i);
                    have_origin = true;
                }
                at_node_start = false;
            }
            node_len++;
        } else {
            out->error = "invalid path";
            return false;
        }
    }
    if (at_node_start || node_len == 0) {
        out->error = "invalid path";
        return false;
    }

    out->path_offset = path_start;
    out->path_len = path_len;
    out->origin_len = 0;
    for (uint8_t i = 0; i < path_len; i++) {
        if (raw[path_start + i] == ',') {
            break;
        }
        out->origin_len++;
    }
    return true;
}

bool ukhasnet_parse(const uint8_t *raw, uint8_t len, ukhasnet_packet_t *out)
{
    if (out == NULL || raw == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->raw_len = len;

    if (len == 0) {
        out->error = "empty packet";
        return false;
    }
    if (len > UKHASNET_PACKET_MAX_LEN) {
        out->error = "packet too long";
        return false;
    }

    if (!is_digit(raw[0])) {
        out->error = "invalid ttl";
        return false;
    }
    out->ttl = (uint8_t)(raw[0] - '0');

    if (len < 2 || !is_lower(raw[1])) {
        out->error = "invalid sequence";
        return false;
    }
    out->sequence = (char)raw[1];

    uint8_t pos = 2;
    while (pos < len) {
        uint8_t c = raw[pos];
        if (c == '[') {
            return parse_path(raw, pos, len, out);
        }
        if (c == ':') {
            uint8_t comment_start = (uint8_t)(pos + 1);
            uint8_t i = comment_start;
            while (i < len && raw[i] != '[') {
                if (!(is_upper(raw[i]) || is_lower(raw[i]) ||
                      is_digit(raw[i]) || is_symbol(raw[i]))) {
                    out->error = "invalid comment";
                    return false;
                }
                i++;
            }
            if (i >= len) {
                out->error = "missing path";
                return false;
            }
            out->has_comment = true;
            out->comment_offset = comment_start;
            out->comment_len = (uint8_t)(i - comment_start);
            return parse_path(raw, i, len, out);
        }

        if (!is_upper(c) || !is_field_code(c)) {
            out->error = is_upper(c) ? "unknown field" : "invalid field code";
            return false;
        }

        uint8_t code = c;
        uint8_t value_start = (uint8_t)(pos + 1);
        uint8_t i = value_start;
        while (i < len) {
            uint8_t v = raw[i];
            if (v == ':' || v == '[' || is_upper(v)) {
                break;
            }
            i++;
        }
        uint8_t value_len = (uint8_t)(i - value_start);
        uint8_t zombie = 0;
        if (!validate_field(code, raw + value_start, value_len, &zombie)) {
            out->error = "invalid field value";
            return false;
        }
        if (out->field_count >= UKHASNET_MAX_FIELDS) {
            out->error = "too many fields";
            return false;
        }
        ukhasnet_field_t *f = &out->fields[out->field_count++];
        f->code = code;
        f->value_offset = value_start;
        f->value_len = value_len;
        f->zombie_value = zombie;
        pos = i;
    }

    out->error = "missing path";
    return false;
}

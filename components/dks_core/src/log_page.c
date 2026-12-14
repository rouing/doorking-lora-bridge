#include "dks_log_page.h"

#include <string.h>

void dks_log_ring_init(dks_log_ring_t *r, uint8_t *buf, size_t cap)
{
    if (!r) {
        return;
    }
    r->buf = buf;
    r->cap = cap;
    r->write_seq = 0U;
    r->len = 0U;
    r->head = 0U;
}

void dks_log_ring_append(dks_log_ring_t *r, const uint8_t *data, size_t data_len)
{
    if (!r || !r->buf || r->cap == 0U || !data || data_len == 0U) {
        return;
    }

    if (data_len >= r->cap) {
        const uint8_t *tail = data + (data_len - r->cap);
        memcpy(r->buf, tail, r->cap);
        r->head = 0U;
        r->len = r->cap;
        r->write_seq += (uint32_t)data_len;
        return;
    }

    size_t first = r->cap - r->head;
    if (first > data_len) {
        first = data_len;
    }
    memcpy(r->buf + r->head, data, first);
    size_t rem = data_len - first;
    if (rem > 0U) {
        memcpy(r->buf, data + first, rem);
    }

    r->head = (r->head + data_len) % r->cap;
    if (r->len + data_len >= r->cap) {
        r->len = r->cap;
    } else {
        r->len += data_len;
    }
    r->write_seq += (uint32_t)data_len;
}

static size_t valid_utf8_len(const uint8_t *p, size_t avail)
{
    if (avail == 0U) {
        return 0U;
    }
    uint8_t b0 = p[0];
    if (b0 >= 0x01U && b0 <= 0x7FU) {
        return 1U;
    }
    if (b0 >= 0xC2U && b0 <= 0xDFU) {
        if (avail >= 2U && (p[1] & 0xC0U) == 0x80U) {
            return 2U;
        }
        return 0U;
    }
    if (b0 == 0xE0U) {
        if (avail >= 3U && (p[1] >= 0xA0U && p[1] <= 0xBFU) && (p[2] & 0xC0U) == 0x80U) {
            return 3U;
        }
        return 0U;
    }
    if ((b0 >= 0xE1U && b0 <= 0xECU) || (b0 >= 0xEEU && b0 <= 0xEFU)) {
        if (avail >= 3U && (p[1] & 0xC0U) == 0x80U && (p[2] & 0xC0U) == 0x80U) {
            return 3U;
        }
        return 0U;
    }
    if (b0 == 0xEDU) {
        if (avail >= 3U && (p[1] >= 0x80U && p[1] <= 0x9FU) && (p[2] & 0xC0U) == 0x80U) {
            return 3U;
        }
        return 0U;
    }
    if (b0 == 0xF0U) {
        if (avail >= 4U && (p[1] >= 0x90U && p[1] <= 0xBFU) &&
            (p[2] & 0xC0U) == 0x80U && (p[3] & 0xC0U) == 0x80U) {
            return 4U;
        }
        return 0U;
    }
    if (b0 >= 0xF1U && b0 <= 0xF3U) {
        if (avail >= 4U && (p[1] & 0xC0U) == 0x80U &&
            (p[2] & 0xC0U) == 0x80U && (p[3] & 0xC0U) == 0x80U) {
            return 4U;
        }
        return 0U;
    }
    if (b0 == 0xF4U) {
        if (avail >= 4U && (p[1] >= 0x80U && p[1] <= 0x8FU) &&
            (p[2] & 0xC0U) == 0x80U && (p[3] & 0xC0U) == 0x80U) {
            return 4U;
        }
        return 0U;
    }
    return 0U;
}

static size_t utf8_expected_len(uint8_t b0)
{
    if (b0 >= 0xC2U && b0 <= 0xDFU) {
        return 2U;
    }
    if (b0 >= 0xE0U && b0 <= 0xEFU) {
        return 3U;
    }
    if (b0 >= 0xF0U && b0 <= 0xF4U) {
        return 4U;
    }
    return 1U;
}

size_t dks_log_ring_read_since(
    const dks_log_ring_t *r,
    uint32_t since,
    char *out,
    size_t max_bytes,
    uint32_t *out_next,
    bool *out_lost)
{
    if (out_next) {
        *out_next = r ? r->write_seq : 0U;
    }
    if (out_lost) {
        *out_lost = false;
    }
    if (!r || !out) {
        return 0U;
    }
    out[0] = '\0';

    if (r->len == 0U || !r->buf || r->cap == 0U) {
        if (out_lost && since != 0U && since != r->write_seq) {
            *out_lost = true;
        }
        return 0U;
    }

    size_t start_offset = 0U;
    size_t avail = 0U;
    uint32_t start_seq = 0U;
    bool lost = false;

    if (since == 0U) {
        start_offset = 0U;
        avail = r->len;
        start_seq = r->write_seq - (uint32_t)r->len;
        lost = false;
    } else {
        uint32_t dist = r->write_seq - since;
        if (dist == 0U) {
            if (out_next) {
                *out_next = r->write_seq;
            }
            if (out_lost) {
                *out_lost = false;
            }
            return 0U;
        }
        if (dist > (uint32_t)r->len) {
            lost = true;
            start_offset = 0U;
            avail = r->len;
            start_seq = r->write_seq - (uint32_t)r->len;
        } else {
            lost = false;
            start_offset = r->len - (size_t)dist;
            avail = (size_t)dist;
            start_seq = since;
        }
    }

    if (out_lost) {
        *out_lost = lost;
    }
    if (max_bytes == 0U) {
        if (out_next) {
            *out_next = start_seq;
        }
        return 0U;
    }

    size_t oldest_idx = (r->head >= r->len)
                            ? (r->head - r->len)
                            : (r->cap - (r->len - r->head));

    size_t raw_limit = avail < max_bytes ? avail : max_bytes;
    size_t raw_pos = 0U;
    size_t out_len = 0U;

    while (raw_pos < raw_limit) {
        uint8_t tmp[4] = {0, 0, 0, 0};
        size_t rem_avail = avail - raw_pos;
        size_t rem_page = raw_limit - raw_pos;
        size_t gather = rem_avail < 4U ? rem_avail : 4U;
        for (size_t k = 0U; k < gather; k++) {
            size_t ring_idx = (oldest_idx + start_offset + raw_pos + k) % r->cap;
            tmp[k] = r->buf[ring_idx];
        }

        size_t exp_len = utf8_expected_len(tmp[0]);
        /* If a valid-looking multi-byte sequence straddles the page boundary, defer it to next page
         * (unless we are at the start of the page, in which case emit '?' so max < 4 makes progress). */
        if (exp_len > 1U && rem_page < exp_len && rem_avail >= exp_len &&
            valid_utf8_len(tmp, gather) == exp_len) {
            if (raw_pos > 0U) {
                break;
            }
            out[out_len++] = '?';
            raw_pos += 1U;
            continue;
        }

        size_t vlen = valid_utf8_len(tmp, gather < rem_page ? gather : rem_page);
        if (vlen > 0U) {
            for (size_t k = 0U; k < vlen; k++) {
                out[out_len++] = (char)tmp[k];
            }
            raw_pos += vlen;
        } else {
            out[out_len++] = '?';
            raw_pos += 1U;
        }
    }

    out[out_len] = '\0';
    if (out_next) {
        *out_next = start_seq + (uint32_t)raw_pos;
    }
    return out_len;
}

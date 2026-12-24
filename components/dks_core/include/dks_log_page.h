#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *buf;
    size_t cap;
    uint32_t write_seq;
    size_t len;
    size_t head;
} dks_log_ring_t;

void dks_log_ring_init(dks_log_ring_t *r, uint8_t *buf, size_t cap);
void dks_log_ring_append(dks_log_ring_t *r, const uint8_t *data, size_t data_len);

/*
 * Read up to `max_bytes` from `r` starting at `since` (0 = oldest byte in ring).
 * `out` must have capacity >= max_bytes + 1 and is always NUL-terminated.
 * Invalid UTF-8 sequences are replaced with '?'.
 * Sets *out_next to the next byte sequence number and *out_lost to true when
 * `since != 0` and older bytes were overwritten.
 */
size_t dks_log_ring_read_since(const dks_log_ring_t *r, uint32_t since, char *out, size_t max_bytes, uint32_t *out_next,
                               bool *out_lost);

#ifdef __cplusplus
}
#endif

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t win[5];
    uint8_t len;
} dks_trigger_scan_t;

void dks_trigger_reset(dks_trigger_scan_t *state);

/* Feed bytes into the sliding window; returns true if "+++\r\n" occurred in this chunk. */
bool dks_trigger_feed(dks_trigger_scan_t *state, const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

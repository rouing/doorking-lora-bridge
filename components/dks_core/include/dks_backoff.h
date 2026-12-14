#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_BACKOFF_MIN_S 1U
#define DKS_BACKOFF_MAX_S 60U

typedef uint32_t (*dks_rand_u32_fn)(void *ctx);

/* Apply +/-20% jitter to base_s (minimum 1 s). If rng is NULL, returns base_s (min 1). */
uint32_t dks_backoff_apply_jitter_20pct(uint32_t base_s, dks_rand_u32_fn rng, void *rng_ctx);

/*
 * Compute reconnect delay in seconds from WebSocket close code and HTTP handshake status.
 * Updates *exp_backoff_s in place (reset to DKS_BACKOFF_MIN_S on explicit codes, doubled up
 * to DKS_BACKOFF_MAX_S on exponential fallback).
 */
uint32_t dks_backoff_compute(uint16_t close_code,
                             int32_t http_status,
                             uint32_t *exp_backoff_s,
                             dks_rand_u32_fn rng,
                             void *rng_ctx);

#ifdef __cplusplus
}
#endif

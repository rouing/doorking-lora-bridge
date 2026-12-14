#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_CLOSE_DRAIN_TIMEOUT_US 4000000LL

typedef struct {
    bool active;
    bool timed_out;
    int64_t deadline_us;
} dks_close_drain_t;

void dks_close_drain_init(dks_close_drain_t *d);
void dks_close_drain_start(dks_close_drain_t *d, int64_t now_us);
bool dks_close_drain_should_drop(dks_close_drain_t *d, int64_t now_us, bool write_timed_out);

#ifdef __cplusplus
}
#endif

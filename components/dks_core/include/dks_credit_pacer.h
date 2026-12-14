#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_CREDIT_INTERVAL_US 200000LL
#define DKS_CREDIT_MIN_GAP_US  100000LL

typedef struct {
    bool active;
    bool pending;
    uint32_t session_id;
    uint32_t last_written;
    int64_t last_sent_us;
    int64_t next_due_us;
} dks_credit_pacer_t;

void dks_credit_pacer_init(dks_credit_pacer_t *p);
void dks_credit_pacer_on_session_open(dks_credit_pacer_t *p, uint32_t session_id, int64_t now_us);
void dks_credit_pacer_on_session_close(dks_credit_pacer_t *p);

/* Record newly written bytes and remaining buffered bytes; schedules next credit deadline. */
void dks_credit_pacer_on_write(dks_credit_pacer_t *p,
                               uint32_t session_id,
                               uint32_t total_written,
                               size_t remaining_bytes,
                               int64_t now_us);

/*
 * Check if a credit frame is due at now_us.
 * If due, outputs session_id and written, updates internal timestamps, and returns true.
 * Always writes the next scheduled deadline (or INT64_MAX if none) to *out_next_due_us if non-NULL.
 */
bool dks_credit_pacer_poll(dks_credit_pacer_t *p,
                           size_t remaining_bytes,
                           int64_t now_us,
                           uint32_t *out_session_id,
                           uint32_t *out_written,
                           int64_t *out_next_due_us);

int64_t dks_credit_pacer_next_due_us(const dks_credit_pacer_t *p, size_t remaining_bytes);

#ifdef __cplusplus
}
#endif

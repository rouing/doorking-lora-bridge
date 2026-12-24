#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DKS_RESTART_COMMAND = 0,
    DKS_RESTART_TIMER,
    DKS_RESTART_LOCAL_RESET,
} dks_restart_kind_t;

typedef enum {
    DKS_PORT_FREE = 0,
    DKS_PORT_SESSION,
    DKS_PORT_RCT,
} dks_port_state_t;

typedef enum {
    DKS_RESTART_PROCEED = 0,
    DKS_RESTART_REFUSE_SESSION_OPEN,
    DKS_RESTART_REFUSE_BUSY,
    DKS_RESTART_WAIT_RCT,
} dks_restart_action_t;

/**
 * Pure AD-38 restart policy table.
 *
 * - COMMAND:     SESSION -> REFUSE_SESSION_OPEN, RCT -> REFUSE_BUSY, FREE -> PROCEED
 * - TIMER:       SESSION -> WAIT_RCT (caller waits for session end), RCT -> WAIT_RCT, FREE -> PROCEED
 * - LOCAL_RESET: SESSION -> PROCEED (local operator outranks session), RCT -> WAIT_RCT, FREE -> PROCEED
 */
dks_restart_action_t dks_restart_decide(dks_restart_kind_t kind, dks_port_state_t port_state);

/**
 * Returns the PC-15 error code string for a refusal action, or NULL if not a refusal.
 */
const char *dks_restart_refusal_code(dks_restart_action_t action);

/* 30-minute PENDING_VERIFY rollback deadline (Wave F12, RC-24, AD-38). */
#define DKS_OTA_ROLLBACK_DEADLINE_MS 1800000ULL

typedef struct {
    bool armed;
    bool welcome_seen;
    uint64_t armed_at_ms;
} dks_rollback_deadline_t;

void dks_rollback_deadline_init(dks_rollback_deadline_t *d, bool pending_verify, uint64_t now_ms);

void dks_rollback_deadline_on_welcome(dks_rollback_deadline_t *d);

bool dks_rollback_deadline_expired(const dks_rollback_deadline_t *d, uint64_t now_ms);

/*
 * Evaluate rollback deadline against AD-38 timer restart policy:
 *   - If not expired: *out_should_rollback = false, returns DKS_RESTART_PROCEED.
 *   - If expired and port_state == FREE: *out_should_rollback = true, returns DKS_RESTART_PROCEED.
 *   - If expired and port_state != FREE: *out_should_rollback = false, returns DKS_RESTART_WAIT_RCT.
 */
dks_restart_action_t dks_rollback_deadline_decide(const dks_rollback_deadline_t *d, uint64_t now_ms,
                                                  dks_port_state_t port_state, bool *out_should_rollback);

#ifdef __cplusplus
}
#endif

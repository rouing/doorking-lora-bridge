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

#ifdef __cplusplus
}
#endif

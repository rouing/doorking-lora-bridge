#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DKS_SESSION_OWNER_NONE = 0,
    DKS_SESSION_OWNER_SESSION,
    DKS_SESSION_OWNER_RCT,
} dks_session_owner_t;

typedef enum {
    DKS_SESSION_OPEN_OK = 0,
    DKS_SESSION_OPEN_BUSY,
    DKS_SESSION_OPEN_ACK_FAILED,
} dks_session_open_status_t;

typedef struct {
    void *ctx;
    bool restart_pending;
    bool update_mode_marked;
    bool (*acquire_session)(void *ctx, dks_session_owner_t *owner_out);
    void (*discard_rx)(void *ctx);
    void (*discard_tx)(void *ctx);
    bool (*send_ack_open)(void *ctx);
    void (*release_owner)(void *ctx);
} dks_session_open_params_t;

/**
 * Pure DC-11 decision helper for session open.
 * Maps refusal reasons strictly to:
 *   - "restarting"
 *   - "radio_update_mode"
 *   - "radio_command"
 *   - "busy"
 * On DKS_SESSION_OPEN_OK, *reason_out is set to NULL.
 */
dks_session_open_status_t dks_session_open_decide(bool restart_pending, bool update_mode_marked, bool acquire_ok,
                                                  dks_session_owner_t current_owner, const char **reason_out);

/**
 * Execute the DC-11 session open sequence:
 * 1. Check restart_pending / update_mode_marked
 * 2. Acquire SESSION owner
 * 3. discard_rx() -> discard_tx() -> send_ack_open()
 * 4. If send_ack_open() fails, call release_owner() and return DKS_SESSION_OPEN_ACK_FAILED.
 */
dks_session_open_status_t dks_session_open_exec(const dks_session_open_params_t *params, const char **reason_out);

#ifdef __cplusplus
}
#endif

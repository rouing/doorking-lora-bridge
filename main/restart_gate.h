#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "dks_restart_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DKS_RESTART_REASON_CONFIGURE = 0,
    DKS_RESTART_REASON_CONSOLE_CMD,
    DKS_RESTART_REASON_ADMIN_CMD,
    DKS_RESTART_REASON_AUTO_RECOVERY,
    DKS_RESTART_REASON_TRIAL_REVERT,
    DKS_RESTART_REASON_OTA,
    DKS_RESTART_REASON_OTA_ROLLBACK,
    DKS_RESTART_REASON_RESET_SETTINGS,
    DKS_RESTART_REASON_FACTORY_RESET,
} dks_restart_reason_t;

/**
 * Returns true once a restart has been accepted and is pending (AD-38).
 * While true, session open and RCTs MUST reply busy ("reason":"restarting").
 */
bool dks_restart_gate_is_pending(void);

/**
 * Atomically reserve the restart gate before mutating persistent state (e.g. NVS save).
 * Returns DKS_RESTART_PROCEED if reserved; otherwise clears pending (if it just set it)
 * and returns the refusal action (DKS_RESTART_REFUSE_SESSION_OPEN or DKS_RESTART_REFUSE_BUSY).
 */
dks_restart_action_t dks_restart_gate_reserve(dks_restart_kind_t kind);

/**
 * Release a previously reserved restart gate (e.g. if NVS save failed).
 */
void dks_restart_gate_release(void);

/**
 * Commit an already-reserved restart after delay_ms using DKS_RESTART_TIMER wait semantics.
 * If task creation fails, releases the reservation and returns an error.
 */
esp_err_t dks_restart_gate_commit_ms(dks_restart_reason_t reason, uint32_t delay_ms);

/**
 * Check AD-38 policy without restarting. Returns the decision for the current serial port state.
 */
dks_restart_action_t dks_restart_gate_check(dks_restart_kind_t kind);

/**
 * Single restart gate (AD-38). Sole caller of esp_restart() in the entire firmware.
 * Flushes the RTC backoff/button record (AD-23) immediately before esp_restart().
 * Returns ESP_ERR_INVALID_STATE if refused (e.g. COMMAND while session/RCT holds port).
 */
esp_err_t dks_restart(dks_restart_reason_t reason, dks_restart_kind_t kind);

/**
 * Unconditional restart (no AD-38 wait/refuse) for unrecoverable states such as a hung
 * WebSocket teardown. Does not return. Prefer dks_restart() everywhere else.
 */
void dks_restart_force_now(dks_restart_reason_t reason);

/**
 * Mark restart pending immediately (blocking new sessions/RCTs) and invoke
 * dks_restart(reason, kind) after delay_ms (e.g. 1200 ms after configure).
 * Refuses if AD-38 refuses or a restart is already pending.
 */
esp_err_t dks_restart_schedule_ms(dks_restart_reason_t reason, dks_restart_kind_t kind,
                                  uint32_t delay_ms);

/**
 * Optional pre-restart hook invoked right before esp_restart() (e.g. wipe NVS after RCT ends
 * on a local reset).
 */
typedef void (*dks_pre_restart_cb_t)(void);
esp_err_t dks_restart_with_hook(dks_restart_reason_t reason, dks_restart_kind_t kind,
                                dks_pre_restart_cb_t pre_restart_cb);

#ifdef __cplusplus
}
#endif

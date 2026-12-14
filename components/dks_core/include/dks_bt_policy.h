#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_BT_OFFLINE_START_S    600U
#define DKS_BT_RECONNECT_GRACE_S  30U

typedef enum {
    DKS_BT_REASON_NONE = 0,
    DKS_BT_REASON_UNLINKED,
    DKS_BT_REASON_OFFLINE,
    DKS_BT_REASON_MANUAL,
} dks_bt_reason_t;

typedef enum {
    DKS_BT_MANUAL_IGNORED_UNLINKED = 0,  /* Already active for first-time setup */
    DKS_BT_MANUAL_IGNORED_CONNECTED,     /* Connected to server; recovery not needed */
    DKS_BT_MANUAL_STARTED,               /* Started immediately for offline recovery */
} dks_bt_manual_result_t;

typedef struct {
    bool linked;
    bool ws_connected;
    bool ble_active;
    dks_bt_reason_t reason;

    /* Continuous offline tracking when linked && !ws_connected */
    bool offline_timer_running;
    uint64_t offline_since_s;

    /* Grace-window tracking after welcome while BLE was active */
    bool stop_grace_pending;
    bool grace_had_session;
    uint64_t grace_deadline_s;
} dks_bt_policy_t;

typedef struct {
    bool adv_enabled;       /* Desired advertising/availability state (UD-F26 = B) */
    bool should_start_adv;  /* Rising edge: false -> true */
    bool should_stop_adv;   /* Falling edge: true -> false (also terminate active conn) */
    const char *ble_reason; /* "unlinked" | "offline" | "manual" | NULL */
} dks_bt_action_t;

/* Initialize policy state. Starts active ("unlinked") if linked == false. */
void dks_bt_policy_init(dks_bt_policy_t *p, bool linked, uint64_t now_s);

/* Update linked state (e.g. 0 -> 1 on local_user_set, or 1 -> 0 on reset-settings). */
dks_bt_action_t dks_bt_policy_set_linked(
    dks_bt_policy_t *p,
    bool linked,
    bool ble_session_active,
    uint64_t now_s);

/* Notify WS authenticated welcome received or WS disconnected. */
dks_bt_action_t dks_bt_policy_set_ws_connected(
    dks_bt_policy_t *p,
    bool ws_connected,
    bool ble_session_active,
    uint64_t now_s);

/* Periodic tick to evaluate 600 s offline auto-start and 30 s / active-session grace stop. */
dks_bt_action_t dks_bt_policy_tick(
    dks_bt_policy_t *p,
    bool ble_session_active,
    uint64_t now_s);

/* Console `ble start` (CC-13) or external button offline press. */
dks_bt_manual_result_t dks_bt_policy_manual_start(
    dks_bt_policy_t *p,
    uint64_t now_s,
    dks_bt_action_t *out_action);

/* Canonical PC-5 bleReason string ("unlinked", "offline", "manual", or NULL). */
const char *dks_bt_reason_str(dks_bt_reason_t reason);

#ifdef __cplusplus
}
#endif

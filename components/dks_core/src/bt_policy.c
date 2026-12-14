#include "dks_bt_policy.h"

#include <string.h>

const char *dks_bt_reason_str(dks_bt_reason_t reason)
{
    switch (reason) {
    case DKS_BT_REASON_UNLINKED:
        return "unlinked";
    case DKS_BT_REASON_OFFLINE:
        return "offline";
    case DKS_BT_REASON_MANUAL:
        return "manual";
    case DKS_BT_REASON_NONE:
    default:
        return NULL;
    }
}

static dks_bt_action_t make_action(const dks_bt_policy_t *p, bool was_active)
{
    dks_bt_action_t a = {
        .adv_enabled = p->ble_active,
        .should_start_adv = (!was_active && p->ble_active),
        .should_stop_adv = (was_active && !p->ble_active),
        .ble_reason = dks_bt_reason_str(p->reason),
    };
    return a;
}

static void stop_ble(dks_bt_policy_t *p)
{
    p->ble_active = false;
    p->reason = DKS_BT_REASON_NONE;
    p->stop_grace_pending = false;
    p->grace_had_session = false;
    p->grace_deadline_s = 0U;
}

static void start_ble(dks_bt_policy_t *p, dks_bt_reason_t reason)
{
    p->ble_active = true;
    p->reason = reason;
    p->stop_grace_pending = false;
    p->grace_had_session = false;
    p->grace_deadline_s = 0U;
}

void dks_bt_policy_init(dks_bt_policy_t *p, bool linked, uint64_t now_s)
{
    if (!p) {
        return;
    }
    memset(p, 0, sizeof(*p));
    p->linked = linked;
    p->ws_connected = false;

    if (!linked) {
        start_ble(p, DKS_BT_REASON_UNLINKED);
    } else {
        p->offline_timer_running = true;
        p->offline_since_s = now_s;
    }
}

dks_bt_action_t dks_bt_policy_set_linked(
    dks_bt_policy_t *p,
    bool linked,
    bool ble_session_active,
    uint64_t now_s)
{
    if (!p) {
        dks_bt_action_t empty = {0};
        return empty;
    }

    bool was_active = p->ble_active;
    p->linked = linked;

    if (!linked) {
        p->offline_timer_running = false;
        start_ble(p, DKS_BT_REASON_UNLINKED);
        return make_action(p, was_active);
    }

    /* linked == true */
    if (p->ws_connected) {
        p->offline_timer_running = false;
        if (p->ble_active && !p->stop_grace_pending) {
            p->stop_grace_pending = true;
            p->grace_had_session = ble_session_active;
            p->grace_deadline_s = now_s + DKS_BT_RECONNECT_GRACE_S;
        }
    } else {
        if (!p->offline_timer_running) {
            p->offline_timer_running = true;
            p->offline_since_s = now_s;
        }
        if (p->ble_active && p->reason == DKS_BT_REASON_UNLINKED) {
            stop_ble(p);
        }
    }

    return make_action(p, was_active);
}

dks_bt_action_t dks_bt_policy_set_ws_connected(
    dks_bt_policy_t *p,
    bool ws_connected,
    bool ble_session_active,
    uint64_t now_s)
{
    if (!p) {
        dks_bt_action_t empty = {0};
        return empty;
    }

    bool was_active = p->ble_active;
    p->ws_connected = ws_connected;

    if (!p->linked) {
        /* Unlinked: always on regardless of WS state */
        p->offline_timer_running = false;
        if (!p->ble_active) {
            start_ble(p, DKS_BT_REASON_UNLINKED);
        }
        return make_action(p, was_active);
    }

    if (ws_connected) {
        /* Authenticated welcome received while linked */
        p->offline_timer_running = false;
        if (p->ble_active && !p->stop_grace_pending) {
            p->stop_grace_pending = true;
            p->grace_had_session = ble_session_active;
            p->grace_deadline_s = now_s + DKS_BT_RECONNECT_GRACE_S;
        }
    } else {
        /* Disconnected: cancel any pending stop grace and start 600 s offline timer */
        p->stop_grace_pending = false;
        p->grace_had_session = false;
        p->grace_deadline_s = 0U;
        p->offline_timer_running = true;
        p->offline_since_s = now_s;
    }

    return make_action(p, was_active);
}

dks_bt_action_t dks_bt_policy_tick(
    dks_bt_policy_t *p,
    bool ble_session_active,
    uint64_t now_s)
{
    if (!p) {
        dks_bt_action_t empty = {0};
        return empty;
    }

    bool was_active = p->ble_active;

    if (!p->linked) {
        if (!p->ble_active) {
            start_ble(p, DKS_BT_REASON_UNLINKED);
        }
        return make_action(p, was_active);
    }

    if (p->ws_connected) {
        if (p->ble_active && p->stop_grace_pending) {
            if (ble_session_active) {
                p->grace_had_session = true;
            }
            if (now_s >= p->grace_deadline_s ||
                (p->grace_had_session && !ble_session_active)) {
                stop_ble(p);
            }
        }
        return make_action(p, was_active);
    }

    /* linked && !ws_connected */
    if (!p->ble_active && p->offline_timer_running &&
        now_s >= p->offline_since_s &&
        (now_s - p->offline_since_s) >= DKS_BT_OFFLINE_START_S) {
        start_ble(p, DKS_BT_REASON_OFFLINE);
    }

    return make_action(p, was_active);
}

dks_bt_manual_result_t dks_bt_policy_manual_start(
    dks_bt_policy_t *p,
    uint64_t now_s,
    dks_bt_action_t *out_action)
{
    (void)now_s;
    if (!p) {
        if (out_action) {
            memset(out_action, 0, sizeof(*out_action));
        }
        return DKS_BT_MANUAL_IGNORED_CONNECTED;
    }

    bool was_active = p->ble_active;

    if (!p->linked) {
        if (out_action) {
            *out_action = make_action(p, was_active);
        }
        return DKS_BT_MANUAL_IGNORED_UNLINKED;
    }

    if (p->ws_connected) {
        if (out_action) {
            *out_action = make_action(p, was_active);
        }
        return DKS_BT_MANUAL_IGNORED_CONNECTED;
    }

    if (!p->ble_active) {
        start_ble(p, DKS_BT_REASON_MANUAL);
    }
    if (out_action) {
        *out_action = make_action(p, was_active);
    }
    return DKS_BT_MANUAL_STARTED;
}

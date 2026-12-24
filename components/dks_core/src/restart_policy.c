#include "dks_restart_policy.h"

#include <stddef.h>

dks_restart_action_t dks_restart_decide(dks_restart_kind_t kind, dks_port_state_t port_state)
{
    switch (kind) {
    case DKS_RESTART_COMMAND:
        if (port_state == DKS_PORT_SESSION) {
            return DKS_RESTART_REFUSE_SESSION_OPEN;
        }
        if (port_state == DKS_PORT_RCT) {
            return DKS_RESTART_REFUSE_BUSY;
        }
        return DKS_RESTART_PROCEED;

    case DKS_RESTART_TIMER:
        if (port_state == DKS_PORT_FREE) {
            return DKS_RESTART_PROCEED;
        }
        return DKS_RESTART_WAIT_RCT;

    case DKS_RESTART_LOCAL_RESET:
        if (port_state == DKS_PORT_RCT) {
            return DKS_RESTART_WAIT_RCT;
        }
        return DKS_RESTART_PROCEED;

    default:
        return DKS_RESTART_REFUSE_BUSY;
    }
}

const char *dks_restart_refusal_code(dks_restart_action_t action)
{
    switch (action) {
    case DKS_RESTART_REFUSE_SESSION_OPEN:
        return "session_open";
    case DKS_RESTART_REFUSE_BUSY:
        return "busy";
    default:
        return NULL;
    }
}

void dks_rollback_deadline_init(dks_rollback_deadline_t *d, bool pending_verify, uint64_t now_ms)
{
    if (!d) {
        return;
    }
    d->armed = pending_verify;
    d->welcome_seen = false;
    d->armed_at_ms = now_ms;
}

void dks_rollback_deadline_on_welcome(dks_rollback_deadline_t *d)
{
    if (!d) {
        return;
    }
    d->armed = false;
    d->welcome_seen = true;
}

bool dks_rollback_deadline_expired(const dks_rollback_deadline_t *d, uint64_t now_ms)
{
    if (!d || !d->armed || d->welcome_seen) {
        return false;
    }
    if (now_ms < d->armed_at_ms) {
        return false;
    }
    return (now_ms - d->armed_at_ms) >= DKS_OTA_ROLLBACK_DEADLINE_MS;
}

dks_restart_action_t dks_rollback_deadline_decide(const dks_rollback_deadline_t *d, uint64_t now_ms,
                                                  dks_port_state_t port_state, bool *out_should_rollback)
{
    if (out_should_rollback) {
        *out_should_rollback = false;
    }
    if (!dks_rollback_deadline_expired(d, now_ms)) {
        return DKS_RESTART_PROCEED;
    }
    dks_restart_action_t act = dks_restart_decide(DKS_RESTART_TIMER, port_state);
    if (out_should_rollback) {
        *out_should_rollback = (act == DKS_RESTART_PROCEED);
    }
    return act;
}

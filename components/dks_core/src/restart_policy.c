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

#include "dks_session_seq.h"

dks_session_open_status_t dks_session_open_decide(
    bool restart_pending,
    bool update_mode_marked,
    bool acquire_ok,
    dks_session_owner_t current_owner,
    const char **reason_out)
{
    const char *reason = NULL;
    dks_session_open_status_t status = DKS_SESSION_OPEN_OK;

    if (restart_pending) {
        reason = "restarting";
        status = DKS_SESSION_OPEN_BUSY;
    } else if (update_mode_marked) {
        reason = "radio_update_mode";
        status = DKS_SESSION_OPEN_BUSY;
    } else if (!acquire_ok) {
        reason = (current_owner == DKS_SESSION_OWNER_RCT) ? "radio_command" : "busy";
        status = DKS_SESSION_OPEN_BUSY;
    }

    if (reason_out != NULL) {
        *reason_out = reason;
    }
    return status;
}

dks_session_open_status_t dks_session_open_exec(
    const dks_session_open_params_t *params,
    const char **reason_out)
{
    if (params == NULL) {
        if (reason_out != NULL) {
            *reason_out = "busy";
        }
        return DKS_SESSION_OPEN_BUSY;
    }

    if (params->restart_pending || params->update_mode_marked) {
        return dks_session_open_decide(
            params->restart_pending,
            params->update_mode_marked,
            false,
            DKS_SESSION_OWNER_NONE,
            reason_out);
    }

    dks_session_owner_t owner = DKS_SESSION_OWNER_NONE;
    bool acquired = false;
    if (params->acquire_session != NULL) {
        acquired = params->acquire_session(params->ctx, &owner);
    }

    dks_session_open_status_t decision = dks_session_open_decide(
        false,
        false,
        acquired,
        owner,
        reason_out);
    if (decision != DKS_SESSION_OPEN_OK) {
        return decision;
    }

    if (params->discard_rx != NULL) {
        params->discard_rx(params->ctx);
    }
    if (params->discard_tx != NULL) {
        params->discard_tx(params->ctx);
    }

    bool ack_ok = false;
    if (params->send_ack_open != NULL) {
        ack_ok = params->send_ack_open(params->ctx);
    }
    if (!ack_ok) {
        if (params->release_owner != NULL) {
            params->release_owner(params->ctx);
        }
        return DKS_SESSION_OPEN_ACK_FAILED;
    }

    return DKS_SESSION_OPEN_OK;
}

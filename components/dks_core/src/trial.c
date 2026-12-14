#include "dks_trial.h"

#include <stddef.h>

const char *dks_trial_last_change_str(dks_trial_last_change_t chg)
{
    switch (chg) {
    case DKS_TRIAL_CHG_COMMITTED:
        return "committed";
    case DKS_TRIAL_CHG_REVERTED:
        return "reverted";
    case DKS_TRIAL_CHG_NONE:
    default:
        return "none";
    }
}

void dks_trial_begin(dks_trial_state_t *st)
{
    if (!st) {
        return;
    }
    st->active = true;
}

void dks_trial_on_boot(dks_trial_state_t *st, int64_t uptime_s)
{
    if (!st || !st->active) {
        return;
    }
    st->armed_uptime_s = uptime_s;
}

bool dks_trial_on_welcome(dks_trial_state_t *st)
{
    if (!st || !st->active) {
        return false;
    }
    st->active = false;
    st->last_change = DKS_TRIAL_CHG_COMMITTED;
    return true;
}

bool dks_trial_should_revert(const dks_trial_state_t *st, int64_t uptime_s)
{
    if (!st || !st->active) {
        return false;
    }
    if (uptime_s < st->armed_uptime_s) {
        return false;
    }
    return (uint64_t)(uptime_s - st->armed_uptime_s) >= (uint64_t)DKS_TRIAL_TIMEOUT_S;
}

bool dks_trial_on_revert(dks_trial_state_t *st)
{
    if (!st || !st->active) {
        return false;
    }
    st->active = false;
    st->last_change = DKS_TRIAL_CHG_REVERTED;
    return true;
}

void dks_trial_clear_local(dks_trial_state_t *st)
{
    if (!st) {
        return;
    }
    st->active = false;
}

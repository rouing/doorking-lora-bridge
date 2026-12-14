#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_TRIAL_TIMEOUT_S 300

typedef enum {
    DKS_TRIAL_CHG_NONE = 0,
    DKS_TRIAL_CHG_COMMITTED,
    DKS_TRIAL_CHG_REVERTED,
} dks_trial_last_change_t;

typedef struct {
    bool active;
    dks_trial_last_change_t last_change;
    int64_t armed_uptime_s;
} dks_trial_state_t;

const char *dks_trial_last_change_str(dks_trial_last_change_t chg);

void dks_trial_begin(dks_trial_state_t *st);
void dks_trial_on_boot(dks_trial_state_t *st, int64_t uptime_s);
bool dks_trial_on_welcome(dks_trial_state_t *st);
bool dks_trial_should_revert(const dks_trial_state_t *st, int64_t uptime_s);
bool dks_trial_on_revert(dks_trial_state_t *st);
void dks_trial_clear_local(dks_trial_state_t *st);

#ifdef __cplusplus
}
#endif

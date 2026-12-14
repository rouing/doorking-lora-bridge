#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "dks_at_txn.h"
#include "dks_radio_state.h"

#ifdef __cplusplus
extern "C" {
#endif

void radio_txn_init(void);
void radio_txn_clear_rtc(void);

dks_rct_err_t radio_txn_run(
    const char *const *cmds,
    size_t count,
    bool console_mode,
    dks_at_txn_result_t *out);

dks_radio_state_t radio_txn_get_state(void);
const char *radio_txn_get_state_str(void);
bool radio_txn_is_update_mode(void);
void radio_txn_set_unknown(void);
void radio_txn_note_cut_session(void);
void radio_txn_on_usb_disconnect(void);

#ifdef __cplusplus
}
#endif

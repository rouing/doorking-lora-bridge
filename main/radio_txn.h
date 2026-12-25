#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "dks_at_txn.h"
#include "dks_e220.h"
#include "esp_err.h"
#include "dks_radio_state.h"

#ifdef __cplusplus
extern "C" {
#endif

void radio_txn_init(void);
void radio_txn_clear_rtc(void);

dks_rct_err_t radio_txn_run(const char *const *cmds, size_t count, bool console_mode, dks_at_txn_result_t *out);

/*
 * E220 binary config (stick switched to Config mode). Runs at 9600 8N1 under an RCT token and
 * ALWAYS restores 19200 8N1 + releases the token. err_out receives one of: session_open, busy,
 * usb_disconnected, restart_pending, radio_update_mode, serial_unavailable, e220_no_reply,
 * e220_bad_reply, e220_readback_failed, internal_error.
 */
esp_err_t radio_txn_e220_read(dks_e220_cfg_t *out, char *err_out, size_t err_cap);
esp_err_t radio_txn_e220_write(const dks_e220_cfg_t *in, bool preserve_key, dks_e220_cfg_t *out, char *err_out,
                               size_t err_cap);

dks_radio_state_t radio_txn_get_state(void);
const char *radio_txn_get_state_str(void);
bool radio_txn_is_update_mode(void);
void radio_txn_set_unknown(void);
void radio_txn_note_cut_session(void);
void radio_txn_on_usb_disconnect(void);

#ifdef __cplusplus
}
#endif

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dks_at_grammar.h"
#include "dks_at_profile.h"
#include "dks_radio_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_RCT_REPLY_MAX_LEN 256
#define DKS_RCT_CONSOLE_HELP_MAX_LEN 1024

#define DKS_RCT_ENTER_TIMEOUT_MS 1500U
#define DKS_RCT_ENTER_SILENCE_MS 300U
#define DKS_RCT_EXIT_TIMEOUT_MS 1000U
#define DKS_RCT_EXIT_SETTLE_MS 4500U /* GD32F103 bootloader 4.0 s TIM2 window + 500 ms app init */
#define DKS_RCT_QUIET_RX_TX_MS 10000U
#define DKS_RCT_QUIET_OPEN_CUT_MS 60000U

typedef enum {
    DKS_RCT_OK = 0,
    DKS_RCT_ERR_PROFILE_UNVERIFIED,
    DKS_RCT_ERR_SERIAL_UNAVAILABLE,
    DKS_RCT_ERR_COMMAND_REJECTED,
    DKS_RCT_ERR_UPDATE_MODE,
    DKS_RCT_ERR_LINE_BUSY,
    DKS_RCT_ERR_SESSION_OPEN,
    DKS_RCT_ERR_BUSY,
    DKS_RCT_ERR_NO_ENTRY_REPLY,
    DKS_RCT_ERR_NO_REPLY,
    DKS_RCT_ERR_BAD_REPLY,
    DKS_RCT_ERR_USB_DISCONNECTED,
    DKS_RCT_ERR_INVALID_ARG,
} dks_rct_err_t;

typedef struct {
    int (*write)(void *ctx, const uint8_t *buf, size_t len);
    int (*read_bytes)(void *ctx, uint8_t *buf, size_t max_len, uint32_t timeout_ms);
    uint64_t (*now_ms)(void *ctx);
    bool (*is_disconnected)(void *ctx);
    bool (*acquire_rct)(void *ctx, bool *session_holds_out);
    void (*release_rct)(void *ctx);
    void *ctx;
} dks_at_txn_io_t;

typedef struct {
    uint64_t last_rx_ms;
    uint64_t last_tx_ms;
    uint64_t open_ms;
    bool has_cut_session;
    uint64_t cut_session_ms;
    bool update_mode_marked;
    bool console_mode;
} dks_at_txn_precheck_t;

typedef struct {
    char cmd[DKS_AT_CMD_MAX_LEN + 1];
    char reply[DKS_RCT_CONSOLE_HELP_MAX_LEN + 1];
    size_t reply_len;
    bool ok;
    bool truncated;
} dks_at_cmd_result_t;

typedef struct {
    dks_rct_err_t err;
    size_t bad_index;
    dks_radio_state_t radio_state;
    bool update_mode_marked;
    bool exit_attempted;
    bool exit_confirmed;
    dks_at_cmd_result_t results[DKS_AT_MAX_CMDS];
    size_t results_count;
} dks_at_txn_result_t;

/**
 * Run a complete byte-level Radio Command Transaction (Section 2.5).
 * Always releases the RCT owner if acquired.
 */
dks_rct_err_t dks_at_txn_run(const dks_at_txn_io_t *io, const dks_at_profile_t *profile,
                             const dks_at_txn_precheck_t *pre, const char *const *cmds, size_t cmd_count,
                             dks_at_txn_result_t *out);

/**
 * Map an RCT error to its RC-13 / CC-8 error code string.
 */
const char *dks_rct_err_code(dks_rct_err_t err);

#ifdef __cplusplus
}
#endif

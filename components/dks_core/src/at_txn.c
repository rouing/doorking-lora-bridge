#include "dks_at_txn.h"
#include <string.h>

static bool is_disconnected(const dks_at_txn_io_t *io)
{
    return io->is_disconnected != NULL && io->is_disconnected(io->ctx);
}

static bool write_all(const dks_at_txn_io_t *io, const uint8_t *buf, size_t len)
{
    size_t off = 0U;
    while (off < len) {
        if (is_disconnected(io)) {
            return false;
        }
        int n = io->write(io->ctx, buf + off, len - off);
        if (n <= 0) {
            return false;
        }
        off += (size_t)n;
    }
    return !is_disconnected(io);
}

static bool is_prefix(const uint8_t *buf, size_t len, const char *target)
{
    if (target == NULL || target[0] == '\0') {
        return false;
    }
    size_t tlen = strlen(target);
    if (len > tlen) {
        return false;
    }
    return memcmp(buf, target, len) == 0;
}

static bool ends_with_str(const uint8_t *buf, size_t len, const char *suffix)
{
    if (suffix == NULL || suffix[0] == '\0') {
        return false;
    }
    size_t slen = strlen(suffix);
    if (len < slen) {
        return false;
    }
    return memcmp(buf + (len - slen), suffix, slen) == 0;
}

static bool check_quiet_line(const dks_at_txn_precheck_t *pre, uint64_t now)
{
    if (pre == NULL) {
        return false;
    }
    if (now < pre->last_rx_ms || (now - pre->last_rx_ms) < DKS_RCT_QUIET_RX_TX_MS) {
        return false;
    }
    if (now < pre->last_tx_ms || (now - pre->last_tx_ms) < DKS_RCT_QUIET_RX_TX_MS) {
        return false;
    }
    if (now < pre->open_ms || (now - pre->open_ms) < DKS_RCT_QUIET_OPEN_CUT_MS) {
        return false;
    }
    if (pre->has_cut_session) {
        if (now < pre->cut_session_ms || (now - pre->cut_session_ms) < DKS_RCT_QUIET_OPEN_CUT_MS) {
            return false;
        }
    }
    return true;
}

typedef enum {
    SILENCE_OK = 0,
    SILENCE_BROKEN,
    SILENCE_DISCONNECTED,
} silence_res_t;

static silence_res_t wait_enter_silence(const dks_at_txn_io_t *io)
{
    uint64_t sil_start = io->now_ms(io->ctx);
    while (true) {
        if (is_disconnected(io)) {
            return SILENCE_DISCONNECTED;
        }
        uint64_t sil_now = io->now_ms(io->ctx);
        uint64_t sil_elapsed = (sil_now >= sil_start) ? (sil_now - sil_start) : 0ULL;
        if (sil_elapsed >= DKS_RCT_ENTER_SILENCE_MS) {
            return SILENCE_OK;
        }
        uint32_t sil_rem = (uint32_t)(DKS_RCT_ENTER_SILENCE_MS - sil_elapsed);
        uint8_t extra[16];
        int m = io->read_bytes(io->ctx, extra, sizeof(extra), sil_rem);
        if (is_disconnected(io)) {
            return SILENCE_DISCONNECTED;
        }
        if (m > 0) {
            return SILENCE_BROKEN;
        }
    }
}

dks_rct_err_t dks_at_txn_run(const dks_at_txn_io_t *io, const dks_at_profile_t *profile,
                             const dks_at_txn_precheck_t *pre, const char *const *cmds, size_t cmd_count,
                             dks_at_txn_result_t *out)
{
    if (out == NULL) {
        return DKS_RCT_ERR_INVALID_ARG;
    }

    memset(out, 0, sizeof(*out));
    out->radio_state = DKS_RADIO_OK;
    if (pre != NULL) {
        out->update_mode_marked = pre->update_mode_marked;
    }

    if (io == NULL || io->write == NULL || io->read_bytes == NULL || io->now_ms == NULL) {
        out->err = DKS_RCT_ERR_SERIAL_UNAVAILABLE;
        return out->err;
    }

    /* Pre-check 1: profile verified */
    if (!dks_at_profile_validate(profile)) {
        out->err = DKS_RCT_ERR_PROFILE_UNVERIFIED;
        return out->err;
    }

    /* Pre-check 2: stick present */
    if (is_disconnected(io)) {
        out->err = DKS_RCT_ERR_SERIAL_UNAVAILABLE;
        return out->err;
    }

    /* Pre-check 3: grammar + 20,000 ms budget */
    size_t bad_idx = 0U;
    if (!dks_at_check_budget(cmds, cmd_count, profile, &bad_idx)) {
        out->err = DKS_RCT_ERR_COMMAND_REJECTED;
        out->bad_index = bad_idx;
        return out->err;
    }

    /* Pre-check 4: not in update mode */
    if (pre != NULL && pre->update_mode_marked) {
        out->err = DKS_RCT_ERR_UPDATE_MODE;
        out->radio_state = DKS_RADIO_UNKNOWN;
        return out->err;
    }

    /* Pre-check 5: quiet-line */
    uint64_t now = io->now_ms(io->ctx);
    if (!check_quiet_line(pre, now)) {
        out->err = DKS_RCT_ERR_LINE_BUSY;
        return out->err;
    }

    /* Pre-check 6: acquire RCT owner */
    bool acquired = true;
    if (io->acquire_rct != NULL) {
        bool session_holds = false;
        acquired = io->acquire_rct(io->ctx, &session_holds);
        if (!acquired) {
            out->err = session_holds ? DKS_RCT_ERR_SESSION_OPEN : DKS_RCT_ERR_BUSY;
            return out->err;
        }
    }

    /* Step 2: Enter AT mode ("+++\r\n") */
    static const uint8_t k_enter[] = {'+', '+', '+', '\r', '\n'};
    size_t entry_len = strlen(profile->entry_reply);
    size_t already_len = (profile->already_in_at_reply != NULL) ? strlen(profile->already_in_at_reply) : 0U;
    bool entry_is_echo = dks_at_profile_entry_is_echo(profile);
    bool in_at = false;
    bool confirming = false;
    bool send_probe = true;

    while (send_probe) {
        send_probe = false;
        if (!write_all(io, k_enter, sizeof(k_enter))) {
            if (is_disconnected(io)) {
                out->err = DKS_RCT_ERR_USB_DISCONNECTED;
                out->radio_state = DKS_RADIO_OK;
            } else {
                out->err = DKS_RCT_ERR_NO_ENTRY_REPLY;
                out->radio_state = DKS_RADIO_UNKNOWN;
            }
            goto release_and_return;
        }

        uint8_t entry_rx[128];
        size_t entry_rx_len = 0U;
        uint64_t enter_start = io->now_ms(io->ctx);

        while (true) {
            if (is_disconnected(io)) {
                out->err = DKS_RCT_ERR_USB_DISCONNECTED;
                out->radio_state = DKS_RADIO_OK;
                goto release_and_return;
            }

            uint64_t cur = io->now_ms(io->ctx);
            uint64_t elapsed = (cur >= enter_start) ? (cur - enter_start) : 0ULL;
            if (elapsed >= DKS_RCT_ENTER_TIMEOUT_MS || entry_rx_len >= sizeof(entry_rx)) {
                break;
            }

            uint32_t rem = (uint32_t)(DKS_RCT_ENTER_TIMEOUT_MS - elapsed);
            int n = io->read_bytes(io->ctx, entry_rx + entry_rx_len, sizeof(entry_rx) - entry_rx_len, rem);
            if (is_disconnected(io)) {
                out->err = DKS_RCT_ERR_USB_DISCONNECTED;
                out->radio_state = DKS_RADIO_OK;
                goto release_and_return;
            }
            if (n <= 0) {
                break;
            }
            entry_rx_len += (size_t)n;

            /* Check update mode signature 0x3F 0x3E */
            if (entry_rx_len >= 2U && entry_rx[0] == 0x3FU && entry_rx[1] == 0x3EU) {
                out->update_mode_marked = true;
                out->radio_state = DKS_RADIO_UNKNOWN;
                out->err = DKS_RCT_ERR_UPDATE_MODE;
                goto release_and_return;
            }

            bool exact_entry =
                !confirming && entry_rx_len == entry_len && memcmp(entry_rx, profile->entry_reply, entry_len) == 0;
            bool exact_already = already_len > 0U && entry_rx_len == already_len &&
                                 memcmp(entry_rx, profile->already_in_at_reply, already_len) == 0;
            if (exact_entry || exact_already) {
                silence_res_t sr = wait_enter_silence(io);
                if (sr == SILENCE_DISCONNECTED) {
                    out->err = DKS_RCT_ERR_USB_DISCONNECTED;
                    out->radio_state = DKS_RADIO_OK;
                    goto release_and_return;
                }
                if (sr == SILENCE_OK) {
                    /* A trigger echo alone proves nothing: probe once more and require already_in_at_reply. */
                    send_probe = exact_entry && entry_is_echo;
                    confirming = send_probe;
                    in_at = !send_probe;
                }
                break;
            }

            bool could_be_update = (entry_rx_len == 1U && entry_rx[0] == 0x3FU);
            bool could_be_entry = !confirming && is_prefix(entry_rx, entry_rx_len, profile->entry_reply);
            bool could_be_already =
                (already_len > 0U) && is_prefix(entry_rx, entry_rx_len, profile->already_in_at_reply);
            if (!could_be_update && !could_be_entry && !could_be_already) {
                break;
            }
        }
    }

    if (!in_at) {
        out->err = DKS_RCT_ERR_NO_ENTRY_REPLY;
        out->radio_state = DKS_RADIO_UNKNOWN;
        goto release_and_return;
    }

    /* Step 3: Commands */
    dks_rct_err_t cmd_err = DKS_RCT_OK;
    for (size_t i = 0U; i < cmd_count; i++) {
        char norm_cmd[DKS_AT_CMD_MAX_LEN + 1];
        uint32_t cmd_timeout_ms = DKS_AT_TIMEOUT_STD_MS;
        (void)dks_at_validate_cmd(cmds[i], profile, norm_cmd, sizeof(norm_cmd), &cmd_timeout_ms);

        char wire_cmd[DKS_AT_CMD_MAX_LEN + 3];
        size_t norm_len = strlen(norm_cmd);
        /* NOLINTNEXTLINE(bugprone-not-null-terminated-result) -- length-delimited wire buffer, not a C string */
        memcpy(wire_cmd, norm_cmd, norm_len);
        wire_cmd[norm_len] = '\r';
        wire_cmd[norm_len + 1U] = '\n';

        if (!write_all(io, (const uint8_t *)wire_cmd, norm_len + 2U)) {
            if (is_disconnected(io)) {
                out->err = DKS_RCT_ERR_USB_DISCONNECTED;
                out->radio_state = DKS_RADIO_OK;
            } else {
                out->err = DKS_RCT_ERR_NO_REPLY;
                out->radio_state = DKS_RADIO_UNKNOWN;
            }
            goto release_and_return;
        }

        size_t max_store = (pre != NULL && pre->console_mode && strcmp(norm_cmd, "AT+HELP") == 0)
                               ? DKS_RCT_CONSOLE_HELP_MAX_LEN
                               : DKS_RCT_REPLY_MAX_LEN;
        dks_at_cmd_result_t *res = &out->results[out->results_count];
        memset(res, 0, sizeof(*res));
        memcpy(res->cmd, norm_cmd, norm_len + 1U);

        uint8_t tail_buf[128];
        size_t tail_len = 0U;
        size_t total_rx = 0U;
        bool got_ok = false;
        bool got_err = false;
        uint64_t cmd_start = io->now_ms(io->ctx);

        while (true) {
            if (is_disconnected(io)) {
                out->err = DKS_RCT_ERR_USB_DISCONNECTED;
                out->radio_state = DKS_RADIO_OK;
                goto release_and_return;
            }
            uint64_t cur = io->now_ms(io->ctx);
            uint64_t elapsed = (cur >= cmd_start) ? (cur - cmd_start) : 0ULL;
            if (elapsed >= cmd_timeout_ms) {
                if (cmd_timeout_ms >= DKS_AT_TIMEOUT_LONG_MS && total_rx > 0U) {
                    got_ok = true;
                }
                break;
            }
            uint32_t rem = (uint32_t)(cmd_timeout_ms - elapsed);
            uint32_t wait_ms = rem;
            if (cmd_timeout_ms >= DKS_AT_TIMEOUT_LONG_MS && total_rx > 0U && wait_ms > 200U) {
                wait_ms = 200U;
            }
            uint8_t chunk[128];
            int n = io->read_bytes(io->ctx, chunk, sizeof(chunk), wait_ms);
            if (is_disconnected(io)) {
                out->err = DKS_RCT_ERR_USB_DISCONNECTED;
                out->radio_state = DKS_RADIO_OK;
                goto release_and_return;
            }
            if (n <= 0) {
                if (n == 0 && cmd_timeout_ms >= DKS_AT_TIMEOUT_LONG_MS && total_rx > 0U) {
                    got_ok = true;
                }
                break;
            }

            size_t un = (size_t)n;
            total_rx += un;

            /* Store up to max_store bytes in res->reply */
            if (res->reply_len < max_store) {
                size_t space = max_store - res->reply_len;
                size_t to_copy = (un < space) ? un : space;
                memcpy(res->reply + res->reply_len, chunk, to_copy);
                res->reply_len += to_copy;
                res->reply[res->reply_len] = '\0';
                if (un > space) {
                    res->truncated = true;
                }
            } else {
                res->truncated = true;
            }

            /* Maintain sliding tail for ok_reply / err_reply matching */
            if (un >= sizeof(tail_buf)) {
                memcpy(tail_buf, chunk + (un - sizeof(tail_buf)), sizeof(tail_buf));
                tail_len = sizeof(tail_buf);
            } else {
                if (tail_len + un > sizeof(tail_buf)) {
                    size_t drop = (tail_len + un) - sizeof(tail_buf);
                    memmove(tail_buf, tail_buf + drop, tail_len - drop);
                    tail_len -= drop;
                }
                memcpy(tail_buf + tail_len, chunk, un);
                tail_len += un;
            }

            if (ends_with_str(tail_buf, tail_len, profile->ok_reply)) {
                got_ok = true;
                break;
            }
            if (ends_with_str(tail_buf, tail_len, profile->err_reply)) {
                got_err = true;
                break;
            }
        }

        if (got_ok || got_err) {
            res->ok = got_ok;
            out->results_count++;
        } else if (total_rx == 0U) {
            /* Complete silence: stop WITHOUT sending AT+EXIT */
            out->err = DKS_RCT_ERR_NO_REPLY;
            out->radio_state = DKS_RADIO_UNKNOWN;
            out->exit_attempted = false;
            out->exit_confirmed = false;
            goto release_and_return;
        } else {
            /* Unrecognized bytes: record partial result, stop commands and go to Exit */
            res->ok = false;
            out->results_count++;
            cmd_err = DKS_RCT_ERR_BAD_REPLY;
            break;
        }
    }

    /* Step 4: Exit ("AT+EXIT\r\n" sent ONCE) */
    static const uint8_t k_exit[] = {'A', 'T', '+', 'E', 'X', 'I', 'T', '\r', '\n'};
    out->exit_attempted = true;
    if (!write_all(io, k_exit, sizeof(k_exit))) {
        if (is_disconnected(io)) {
            out->err = DKS_RCT_ERR_USB_DISCONNECTED;
            out->radio_state = DKS_RADIO_OK;
        } else {
            out->err = (cmd_err != DKS_RCT_OK) ? cmd_err : DKS_RCT_ERR_NO_REPLY;
            out->radio_state = DKS_RADIO_UNKNOWN;
        }
        goto release_and_return;
    }

    uint8_t exit_rx[128];
    size_t exit_rx_len = 0U;
    size_t exit_len = strlen(profile->exit_reply);
    uint64_t exit_start = io->now_ms(io->ctx);

    while (true) {
        if (is_disconnected(io)) {
            out->err = DKS_RCT_ERR_USB_DISCONNECTED;
            out->radio_state = DKS_RADIO_OK;
            goto release_and_return;
        }
        uint64_t cur = io->now_ms(io->ctx);
        uint64_t elapsed = (cur >= exit_start) ? (cur - exit_start) : 0ULL;
        if (elapsed >= DKS_RCT_EXIT_TIMEOUT_MS || exit_rx_len >= sizeof(exit_rx)) {
            break;
        }
        uint32_t rem = (uint32_t)(DKS_RCT_EXIT_TIMEOUT_MS - elapsed);
        int n = io->read_bytes(io->ctx, exit_rx + exit_rx_len, sizeof(exit_rx) - exit_rx_len, rem);
        if (is_disconnected(io)) {
            out->err = DKS_RCT_ERR_USB_DISCONNECTED;
            out->radio_state = DKS_RADIO_OK;
            goto release_and_return;
        }
        if (n <= 0) {
            break;
        }
        exit_rx_len += (size_t)n;
        if (exit_rx_len == exit_len && memcmp(exit_rx, profile->exit_reply, exit_len) == 0) {
            out->exit_confirmed = true;
            break;
        }
        if (!is_prefix(exit_rx, exit_rx_len, profile->exit_reply)) {
            break;
        }
    }

    /* Settle for DKS_RCT_EXIT_SETTLE_MS, discarding input */
    uint64_t settle_start = io->now_ms(io->ctx);
    while (true) {
        if (is_disconnected(io)) {
            out->err = DKS_RCT_ERR_USB_DISCONNECTED;
            out->radio_state = DKS_RADIO_OK;
            goto release_and_return;
        }
        uint64_t cur = io->now_ms(io->ctx);
        uint64_t elapsed = (cur >= settle_start) ? (cur - settle_start) : 0ULL;
        if (elapsed >= DKS_RCT_EXIT_SETTLE_MS) {
            break;
        }
        uint32_t rem = (uint32_t)(DKS_RCT_EXIT_SETTLE_MS - elapsed);
        uint8_t discard[64];
        (void)io->read_bytes(io->ctx, discard, sizeof(discard), rem);
    }

    out->radio_state = out->exit_confirmed ? DKS_RADIO_OK : DKS_RADIO_UNKNOWN;
    out->err = cmd_err;

release_and_return:
    if (io->release_rct != NULL) {
        io->release_rct(io->ctx);
    }
    return out->err;
}

const char *dks_rct_err_code(dks_rct_err_t err)
{
    switch (err) {
    case DKS_RCT_OK:
        return "ok";
    case DKS_RCT_ERR_PROFILE_UNVERIFIED:
        return "radio_profile_unverified";
    case DKS_RCT_ERR_SERIAL_UNAVAILABLE:
        return "serial_unavailable";
    case DKS_RCT_ERR_COMMAND_REJECTED:
        return "radio_command_rejected";
    case DKS_RCT_ERR_UPDATE_MODE:
        return "radio_update_mode";
    case DKS_RCT_ERR_LINE_BUSY:
        return "radio_line_busy";
    case DKS_RCT_ERR_SESSION_OPEN:
        return "session_open";
    case DKS_RCT_ERR_BUSY:
        return "busy";
    case DKS_RCT_ERR_NO_ENTRY_REPLY:
        return "radio_no_entry_reply";
    case DKS_RCT_ERR_NO_REPLY:
        return "radio_no_reply";
    case DKS_RCT_ERR_BAD_REPLY:
        return "radio_no_reply";
    case DKS_RCT_ERR_USB_DISCONNECTED:
        return "usb_disconnected";
    case DKS_RCT_ERR_INVALID_ARG:
        return "invalid_arg";
    default:
        return "internal_error";
    }
}

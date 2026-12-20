#include "console_internal.h"

static const char *TAG = "console";


static char s_line_buf[CONSOLE_NDJSON_MAX + 1U];
static char s_resp_buf[CONSOLE_RESP_BUF];
char s_out_buf[CONSOLE_OUT_BUF];
char s_prompt_buf[128];

/* Peek + WDT-safe linenoise reader state (used only on console_task) */
static bool s_prev_cr = false;
static bool s_has_peek = false;
static uint8_t s_peek_ch = 0;
static bool s_probe_skip = false;
static int64_t s_dsr_deadline_us = 0;
static uint8_t s_replay_buf[20];
static size_t s_replay_len = 0;
static size_t s_replay_pos = 0;


/* Staged configuration state (committed atomically via "save", cancelled via "discard") */
static bool s_staged_dirty = false;
static bool s_staged_needs_restart = false;
static bridge_config_t s_staged_cfg;
#ifdef CONFIG_DKS_ENABLE_WIRELESS
static bool s_staged_eap_dirty = false;
static bool s_staged_eap_clear = false;
static wifi_eap_config_t s_staged_eap_cfg;
#endif

bool console_has_staged_changes(void)
{
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    return s_staged_dirty || s_staged_eap_dirty;
#else
    return s_staged_dirty;
#endif
}

void console_get_effective_cfg(bridge_config_t *out)
{
    if (!out) {
        return;
    }
    if (s_staged_dirty) {
        *out = s_staged_cfg;
    } else {
        config_store_get(out);
    }
}

void console_stage_begin(void)
{
    if (!s_staged_dirty) {
        config_store_get(&s_staged_cfg);
        s_staged_dirty = true;
    }
}

void console_stage_mark_needs_restart(void)
{
    s_staged_needs_restart = true;
}

#ifdef CONFIG_DKS_ENABLE_WIRELESS
void console_stage_eap_set(const wifi_eap_config_t *cfg)
{
    s_staged_eap_cfg = *cfg;
    s_staged_eap_dirty = true;
    s_staged_eap_clear = false;
}

void console_stage_eap_clear(void)
{
    mbedtls_platform_zeroize(&s_staged_eap_cfg, sizeof(s_staged_eap_cfg));
    s_staged_eap_dirty = true;
    s_staged_eap_clear = true;
}

bool console_stage_eap_get(bool *out_clear, wifi_eap_config_t *out_cfg)
{
    if (!s_staged_eap_dirty) {
        return false;
    }
    if (out_clear != NULL) {
        *out_clear = s_staged_eap_clear;
    }
    if (out_cfg != NULL && !s_staged_eap_clear) {
        *out_cfg = s_staged_eap_cfg;
    }
    return true;
}
#endif

const char *console_prompt(void)
{
    return console_has_staged_changes() ? "dks*> " : "dks> ";
}

void write_str(const char *s)
{
    log_ring_write_console(s);
}

void console_print_save_reminder(void)
{
    write_str("Reminder: unsaved changes — run \"save\" to commit (or \"discard\" to cancel).\r\n");
}

void write_bytes_raw(const char *s, size_t len)
{
    if (uart_is_driver_installed(CONSOLE_UART)) {
        (void)uart_write_bytes(CONSOLE_UART, s, len);
    } else {
        fwrite(s, 1, len, stdout);
        fflush(stdout);
    }
}

static bool select_read_byte(int fd, uint8_t *out, uint32_t timeout_ms)
{
    (void)fd;
    return (uart_read_bytes(CONSOLE_UART, out, 1, pdMS_TO_TICKS(timeout_ms)) == 1);
}

static ssize_t console_linenoise_read(int fd, void *buf, size_t count)
{
    if (!buf || count == 0U) {
        return 0;
    }

    /* Abort linenoise's initial getCursorPosition() probe without eating peeked/pasted input. */
    if (s_probe_skip) {
        s_probe_skip = false;
        return 0;
    }

    if (s_has_peek) {
        s_has_peek = false;
        /* Ensure >= LINENOISE_PASTE_KEY_DELAY (30 ms) only on ESC (e.g. Up-Arrow)
         * so linenoiseEdit() does not treat it as pasted text. */
        if (s_peek_ch == 0x1BU) {
            (void)esp_task_wdt_reset();
            vTaskDelay(pdMS_TO_TICKS(35));
        }
        uint8_t ch = s_peek_ch;
        if (ch == '\r') {
            s_prev_cr = true;
            ch = '\n';
        }
        *(uint8_t *)buf = ch;
        return 1;
    }

    if (s_replay_pos < s_replay_len) {
        if (s_replay_pos == 0U && s_replay_buf[0] == 0x1BU) {
            (void)esp_task_wdt_reset();
            vTaskDelay(pdMS_TO_TICKS(35));
        }
        *(uint8_t *)buf = s_replay_buf[s_replay_pos++];
        if (s_replay_pos >= s_replay_len) {
            s_replay_len = 0;
            s_replay_pos = 0;
        }
        return 1;
    }

    while (true) {
        (void)esp_task_wdt_reset();
        uint8_t b = 0;
        if (!select_read_byte(fd, &b, 5000U)) {
            continue;
        }

        /* Absorb delayed ANSI DSR reply (\x1b[<row>;<col>R) from skipped getCursorPosition(). */
        if (s_dsr_deadline_us > 0) {
            int64_t now_us = esp_timer_get_time();
            if (now_us > s_dsr_deadline_us) {
                s_dsr_deadline_us = 0;
            } else if (b == 0x1BU) {
                uint8_t seq[18];
                size_t slen = 0;
                seq[slen++] = b;
                bool matched_dsr = false;
                uint8_t next = 0;
                if (select_read_byte(fd, &next, 35U)) {
                    seq[slen++] = next;
                    if (next == '[') {
                        bool saw_semi = false;
                        bool saw_digit = false;
                        while (slen < sizeof(seq) && select_read_byte(fd, &next, 35U)) {
                            seq[slen++] = next;
                            if (next >= '0' && next <= '9') {
                                saw_digit = true;
                            } else if (next == ';' && saw_digit && !saw_semi) {
                                saw_semi = true;
                                saw_digit = false;
                            } else if (next == 'R' && saw_semi && saw_digit) {
                                matched_dsr = true;
                                break;
                            } else {
                                break;
                            }
                        }
                    }
                }
                if (matched_dsr) {
                    s_dsr_deadline_us = 0;
                    continue;
                }
                if (slen > 1U) {
                    size_t rem = slen - 1U;
                    memcpy(s_replay_buf, seq + 1U, rem);
                    s_replay_len = rem;
                    s_replay_pos = 0;
                }
                *(uint8_t *)buf = seq[0];
                return 1;
            }
        }

        if (b == '\n' && s_prev_cr) {
            s_prev_cr = false;
            continue;
        }
        s_prev_cr = (b == '\r');
        if (b == '\r') {
            /* ESP-IDF linenoise treats '\n' (0x0A) as ENTER; direct uart_read_bytes
             * bypasses uart_vfs_dev CR->LF translation. */
            b = '\n';
        }

        *(uint8_t *)buf = b;
        return 1;
    }
}

bool read_prompt_line(char *buf, size_t buf_size, uint32_t timeout_ms, bool echo_input, bool mask_input)
{
    if (!buf || buf_size < 2U) {
        return false;
    }
    size_t len = 0;
    int64_t deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000LL;

    while (esp_timer_get_time() < deadline_us) {
        (void)esp_task_wdt_reset();
        uint8_t ch = 0;
        int n = uart_read_bytes(CONSOLE_UART, &ch, 1, pdMS_TO_TICKS(50));
        if (n <= 0) {
            continue;
        }

        if (ch == '\n' && s_prev_cr) {
            s_prev_cr = false;
            continue;
        }
        s_prev_cr = (ch == '\r');

        if (ch == '\r' || ch == '\n') {
            write_str("\r\n");
            buf[len] = '\0';
            return true;
        }

        if (ch == 0x08 || ch == 0x7F) {
            if (len > 0) {
                len--;
                if (echo_input || mask_input) {
                    write_bytes_raw("\b \b", 3);
                }
            }
            continue;
        }

        if (ch >= 0x20 && ch < 0x7F) {
            if (len + 1U < buf_size) {
                buf[len++] = (char)ch;
                if (mask_input) {
                    write_bytes_raw("*", 1);
                } else if (echo_input) {
                    write_bytes_raw((const char *)&ch, 1);
                }
            }
        }
    }

    write_str("\r\nerror: prompt_timeout\r\n");
    buf[0] = '\0';
    return false;
}

void console_reset_settings_hook(void)
{
    (void)config_store_reset();
    ws_bridge_zeroize_claim_code();
    ws_bridge_clear_rtc_backoff();
    radio_txn_clear_rtc();
}

void console_factory_reset_hook(void)
{
    (void)config_store_reset();
    (void)device_identity_wipe_for_factory_key_reset();
    ws_bridge_zeroize_claim_code();
    ws_bridge_clear_rtc_backoff();
    radio_txn_clear_rtc();
}

/* ---------------- Shared helpers & mutators ---------------- */

void print_cfg_update_err(esp_err_t err, const char *err_code, const char *err_msg)
{
    if (err == ESP_ERR_INVALID_STATE) {
        write_str("error: busy: A server/network trial is in progress; try again when it ends.\r\n");
    } else {
        snprintf(s_out_buf, sizeof(s_out_buf), "error: %s: %s\r\n", err_code, err_msg);
        write_str(s_out_buf);
    }
}

void print_restart_refusal(dks_restart_action_t act)
{
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN) {
        write_str("error: session_open: A board session is open; try again when it ends.\r\n");
    } else if (dks_restart_gate_is_pending()) {
        write_str("error: restart_pending: A restart is already scheduled; wait for it to finish.\r\n");
    } else {
        write_str("error: busy: A radio command is running; try again in a few seconds.\r\n");
    }
}

bool stage_config_mutation(config_store_mutator_t mut,
                                  void *ctx,
                                  bool needs_restart,
                                  const char *err_code,
                                  const char *err_msg)
{
    bridge_config_t cand;
    console_get_effective_cfg(&cand);
    esp_err_t err = mut(&cand, ctx);
    if (err == ESP_OK &&
        cand.server_url[0] != '\0' &&
        !config_store_is_host_allowed(cand.server_url)) {
        err = ESP_ERR_INVALID_ARG;
    }
    if (err == ESP_OK && !config_store_validate(&cand)) {
        err = ESP_ERR_INVALID_ARG;
    }
    if (err != ESP_OK) {
        mbedtls_platform_zeroize(&cand, sizeof(cand));
        print_cfg_update_err(err, err_code, err_msg);
        return false;
    }
    console_stage_begin();
    s_staged_cfg = cand;
    if (needs_restart) {
        s_staged_needs_restart = true;
    }
    mbedtls_platform_zeroize(&cand, sizeof(cand));
    return true;
}

void format_utc_time(int64_t epoch_s, char *buf, size_t cap)
{
    time_t t = (time_t)epoch_s;
    struct tm tm_utc;
    if (gmtime_r(&t, &tm_utc) != NULL &&
        strftime(buf, cap, "%Y-%m-%d %H:%M:%S UTC", &tm_utc) > 0) {
        return;
    }
    strlcpy(buf, "unknown", cap);
}

void format_local_time(int64_t epoch_s, char *buf, size_t cap)
{
    time_t t = (time_t)epoch_s;
    struct tm tm_local;
    if (localtime_r(&t, &tm_local) != NULL &&
        strftime(buf, cap, "%Y-%m-%d %H:%M:%S %Z", &tm_local) > 0) {
        return;
    }
    strlcpy(buf, "unknown", cap);
}

/* ---------------- Usage helpers, edit distance & help / ? ---------------- */

bool has_help_flag(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (argv[i] != NULL &&
            (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0)) {
            return true;
        }
    }
    return false;
}

static size_t console_edit_distance(const char *a, const char *b)
{
    size_t la = strlen(a);
    size_t lb = strlen(b);
    if (la > 31U || lb > 31U) {
        return 255U;
    }
    uint8_t prev[32];
    uint8_t curr[32];
    for (size_t j = 0; j <= lb; j++) {
        prev[j] = (uint8_t)j;
    }
    for (size_t i = 1; i <= la; i++) {
        curr[0] = (uint8_t)i;
        unsigned char ca = (unsigned char)tolower((unsigned char)a[i - 1U]);
        for (size_t j = 1; j <= lb; j++) {
            unsigned char cb = (unsigned char)tolower((unsigned char)b[j - 1U]);
            uint8_t cost = (ca == cb) ? 0U : 1U;
            uint8_t del = (uint8_t)(prev[j] + 1U);
            uint8_t ins = (uint8_t)(curr[j - 1U] + 1U);
            uint8_t sub = (uint8_t)(prev[j - 1U] + cost);
            uint8_t m = (del < ins) ? del : ins;
            curr[j] = (sub < m) ? sub : m;
        }
        memcpy(prev, curr, lb + 1U);
    }
    return (size_t)prev[lb];
}

static const char *suggest_closest(const char *input,
                                   const char *const *candidates,
                                   size_t count)
{
    if (input == NULL || input[0] == '\0' || candidates == NULL || count == 0U) {
        return NULL;
    }
    size_t in_len = strlen(input);
    const char *best = NULL;
    size_t best_dist = 3U;
    const char *prefix_match = NULL;

    for (size_t i = 0; i < count; i++) {
        const char *cand = candidates[i];
        if (cand == NULL) {
            continue;
        }
        size_t d = console_edit_distance(input, cand);
        if (d < best_dist) {
            best_dist = d;
            best = cand;
        }
        if (prefix_match == NULL && in_len >= 2U &&
            strncasecmp(cand, input, in_len) == 0) {
            prefix_match = cand;
        }
    }
    if (best != NULL && best_dist <= 1U) {
        return best;
    }
    if (prefix_match != NULL) {
        return prefix_match;
    }
    return best;
}

void print_unknown_subcmd(const char *cmd,
                                 const char *subcmd,
                                 const char *const *candidates,
                                 size_t count)
{
    char safe_sub[32];
    (void)dks_display_sanitize(subcmd ? subcmd : "", safe_sub, sizeof(safe_sub));
    const char *best = suggest_closest(subcmd, candidates, count);
    if (best != NULL) {
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Unknown \"%s\" subcommand: \"%s\"\r\n"
                 "Did you mean: \"%s %s\"?\r\n"
                 "Run \"%s --help\" for usage.\r\n",
                 cmd, safe_sub, cmd, best, cmd);
    } else {
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Unknown \"%s\" subcommand: \"%s\"\r\n"
                 "Run \"%s --help\" for usage.\r\n",
                 cmd, safe_sub, cmd);
    }
    write_str(s_out_buf);
}


static void print_help_all(void);
static const char *suggest_closest_cmd(const char *input);

static void print_save_usage(void)
{
    write_str(
        "save - Commit staged configuration changes to NVS\r\n\r\n"
        "USAGE\r\n"
        "  save [--no-restart]\r\n\r\n"
        "EXAMPLES\r\n"
        "  save\r\n"
        "  save --no-restart\r\n");
}

static void print_discard_usage(void)
{
    write_str(
        "discard - Discard staged configuration changes and restore persisted settings\r\n\r\n"
        "USAGE\r\n"
        "  discard\r\n\r\n"
        "EXAMPLES\r\n"
        "  discard\r\n");
}


static void print_help_usage(void)
{
    write_str(
        "help - Show console commands or help for a specific command\r\n\r\n"
        "USAGE\r\n"
        "  help [command]\r\n"
        "  ? [command]\r\n\r\n"
        "EXAMPLES\r\n"
        "  help\r\n"
        "  help net\r\n"
        "  ? ota\r\n");
}

static void print_qmark_usage(void)
{
    write_str(
        "? - Show console commands or help for a specific command\r\n\r\n"
        "USAGE\r\n"
        "  ? [command]\r\n"
        "  help [command]\r\n\r\n"
        "EXAMPLES\r\n"
        "  ?\r\n"
        "  ? net\r\n");
}

static struct {
    struct arg_str *cmd;
    struct arg_end *end;
} s_help_args;

static int cmd_help_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("help");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_help_args);
    if (nerrors != 0) {
        return print_help_for("help");
    }
    const char *cmd = (s_help_args.cmd->count > 0) ? s_help_args.cmd->sval[0] : NULL;
    return print_help_for(cmd);
}

static struct {
    struct arg_str *cmd;
    struct arg_end *end;
} s_qmark_args;

static int cmd_qmark_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("?");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_qmark_args);
    if (nerrors != 0) {
        return print_help_for("?");
    }
    const char *cmd = (s_qmark_args.cmd->count > 0) ? s_qmark_args.cmd->sval[0] : NULL;
    return print_help_for(cmd);
}


static esp_err_t mut_stage_commit(bridge_config_t *cfg, void *ctx)
{
    const bridge_config_t *staged = (const bridge_config_t *)ctx;
    bool linked = cfg->linked;
    *cfg = *staged;
    cfg->linked = linked;
    return ESP_OK;
}

static struct {
    struct arg_lit *no_restart;
    struct arg_end *end;
} s_save_args;

static int cmd_save_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("save");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_save_args);
    if (nerrors != 0) {
        return print_help_for("save");
    }

    if (!console_has_staged_changes()) {
        write_str("No unsaved changes.\r\n");
        return 0;
    }

    bool do_restart = s_staged_needs_restart && (s_save_args.no_restart->count == 0);
    if (do_restart) {
        dks_restart_action_t act = dks_restart_gate_reserve(DKS_RESTART_COMMAND);
        if (act != DKS_RESTART_PROCEED) {
            print_restart_refusal(act);
            return 1;
        }
    }

    if (s_staged_dirty) {
        esp_err_t upd = config_store_update(mut_stage_commit, &s_staged_cfg);
        if (upd != ESP_OK) {
            if (do_restart) {
                dks_restart_gate_release();
            }
            print_cfg_update_err(upd, "config_save_failed", "Failed to save staged configuration.");
            return 1;
        }
        s_staged_dirty = false;
        mbedtls_platform_zeroize(&s_staged_cfg, sizeof(s_staged_cfg));
    }

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    if (s_staged_eap_dirty) {
        esp_err_t eap_err = s_staged_eap_clear
            ? wifi_eap_clear()
            : wifi_eap_save(&s_staged_eap_cfg);
        if (eap_err != ESP_OK) {
            if (do_restart) {
                dks_restart_gate_release();
            }
            write_str(s_staged_eap_clear
                ? "error: eap_clear_failed: Failed to clear 802.1X credentials.\r\n"
                : "error: eap_save_failed: Failed to save 802.1X credentials.\r\n");
            return 1;
        }
        s_staged_eap_dirty = false;
        s_staged_eap_clear = false;
        mbedtls_platform_zeroize(&s_staged_eap_cfg, sizeof(s_staged_eap_cfg));
    }
#endif

    s_staged_needs_restart = false;
    if (do_restart) {
        write_str("Saved. Restarting in 2 s.\r\n");
        (void)dks_restart_gate_commit_ms(DKS_RESTART_REASON_CONSOLE_CMD, 2000);
    } else {
        write_str("Saved to NVS.\r\n");
    }
    return 0;
}

static struct {
    struct arg_end *end;
} s_discard_args;

static int cmd_discard_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("discard");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_discard_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_discard_args.end, argv[0]);
        return 1;
    }

    bool was_dirty = s_staged_dirty;
    uint8_t staged_phy_mode = s_staged_cfg.eth_phy_mode;

    s_staged_dirty = false;
    s_staged_needs_restart = false;
    mbedtls_platform_zeroize(&s_staged_cfg, sizeof(s_staged_cfg));
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    s_staged_eap_dirty = false;
    s_staged_eap_clear = false;
    mbedtls_platform_zeroize(&s_staged_eap_cfg, sizeof(s_staged_eap_cfg));
#endif

    bridge_config_t cfg;
    config_store_get(&cfg);
    clock_trust_reconfigure_sntp(cfg.ntp_enabled, cfg.ntp_server);
    clock_trust_apply_tz(cfg.timezone[0] ? cfg.timezone : "UTC0");
    eth_mgr_apply_dns(&cfg);
    wifi_mgr_apply_dns(&cfg);
    if (was_dirty && staged_phy_mode != cfg.eth_phy_mode) {
        (void)eth_mgr_set_phy_mode(cfg.eth_phy_mode);
    }
    syslog_sink_configure(cfg.syslog_enabled, cfg.syslog_host, cfg.syslog_port, cfg.hostname);
    net_watchdog_configure(cfg.net_wdt_enabled,
                           (cfg.net_wdt_timeout_s != 0U) ? cfg.net_wdt_timeout_s : NET_WDT_DEFAULT_TIMEOUT_S);
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    wifi_mgr_restore_from_config(&cfg);
#endif
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));

    write_str("Discarded unsaved changes.\r\n");
    return 0;
}



#define CONSOLE_MAX_CMDS 32U

static const dks_cmd_desc_t *s_cmd_registry[CONSOLE_MAX_CMDS];
static size_t s_cmd_registry_count = 0U;

void console_register_cmd(const dks_cmd_desc_t *desc)
{
    if (desc == NULL || s_cmd_registry_count >= CONSOLE_MAX_CMDS) {
        return;
    }
    s_cmd_registry[s_cmd_registry_count++] = desc;
}

static const dks_cmd_desc_t k_core_cmds[] = {
    { "help",    "System",        "Show console commands or help for a command", print_help_usage,    cmd_help_fn,    &s_help_args,    false },
    { "?",       "System",        "Alias for help",                              print_qmark_usage,   cmd_qmark_fn,   &s_qmark_args,   false },
    { "save",    "Configuration", "Commit staged configuration changes to NVS",  print_save_usage,    cmd_save_fn,    &s_save_args,    false },
    { "discard", "Configuration", "Discard staged configuration changes",        print_discard_usage, cmd_discard_fn, &s_discard_args, false },
};

static const char *suggest_closest_cmd(const char *input)
{
    if (input == NULL || input[0] == '\0') {
        return NULL;
    }
    size_t in_len = strlen(input);
    const char *best = NULL;
    size_t best_dist = 3U;
    const char *prefix_match = NULL;

    for (size_t i = 0; i < s_cmd_registry_count; i++) {
#ifndef CONFIG_DKS_ENABLE_WIRELESS
        if (s_cmd_registry[i]->wireless_only) {
            continue;
        }
#endif
        const char *cand = s_cmd_registry[i]->name;
        if (cand == NULL) {
            continue;
        }
        size_t d = console_edit_distance(input, cand);
        if (d < best_dist) {
            best_dist = d;
            best = cand;
        }
        if (prefix_match == NULL && in_len >= 2U &&
            strncasecmp(cand, input, in_len) == 0) {
            prefix_match = cand;
        }
    }
    if (best != NULL && best_dist <= 1U) {
        return best;
    }
    if (prefix_match != NULL) {
        return prefix_match;
    }
    return best;
}

static void print_help_all(void)
{
    snprintf(s_out_buf, sizeof(s_out_buf),
             "dks-bridge v%s (%s)\r\n"
             "DoorKing RS-232 serial bridge console.\r\n\r\n"
             "USAGE\r\n"
             "  <command> [subcommand] [args...]\r\n\r\n",
             esp_app_get_description()->version,
             CONFIG_DKS_BOARD_VARIANT);
    write_str(s_out_buf);

    static const char *const k_groups[] = {
        "System",
        "Diagnostics",
        "Configuration",
        "Network",
        "Radio & Cloud",
        "Maintenance",
    };

    for (size_t g = 0; g < sizeof(k_groups) / sizeof(k_groups[0]); g++) {
        bool printed_hdr = false;
        for (size_t i = 0; i < s_cmd_registry_count; i++) {
            const dks_cmd_desc_t *desc = s_cmd_registry[i];
#ifndef CONFIG_DKS_ENABLE_WIRELESS
            if (desc->wireless_only) {
                continue;
            }
#endif
            if (strcmp(desc->group, k_groups[g]) != 0) {
                continue;
            }
            if (!printed_hdr) {
                snprintf(s_out_buf, sizeof(s_out_buf), "%s\r\n", k_groups[g]);
                write_str(s_out_buf);
                printed_hdr = true;
            }
            snprintf(s_out_buf, sizeof(s_out_buf), "  %-16s%s\r\n",
                     desc->name, desc->summary ? desc->summary : "");
            write_str(s_out_buf);
        }
        if (printed_hdr) {
            write_str("\r\n");
        }
    }

    write_str(
        "EXAMPLES\r\n"
        "  net info\r\n"
#ifdef CONFIG_DKS_ENABLE_WIRELESS
        "  wifi setup\r\n"
#endif
        "  ntp tz America/Chicago\r\n"
        "  ota update latest\r\n"
        "\r\n"
        "Run \"<command> --help\" or \"help <command>\" for subcommands and examples.\r\n");
}

int print_help_for(const char *cmd)
{
    if (cmd == NULL || cmd[0] == '\0') {
        print_help_all();
        return 0;
    }
    for (size_t i = 0; i < s_cmd_registry_count; i++) {
        if (strcasecmp(cmd, s_cmd_registry[i]->name) == 0) {
            if (s_cmd_registry[i]->usage_fn != NULL) {
                s_cmd_registry[i]->usage_fn();
            }
            return 0;
        }
    }

    char safe_cmd[32];
    (void)dks_display_sanitize(cmd, safe_cmd, sizeof(safe_cmd));
    const char *best = suggest_closest_cmd(cmd);
    if (best != NULL) {
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Unknown command: \"%s\"\r\n"
                 "Did you mean: \"%s\"?\r\n"
                 "Run \"help\" to list commands.\r\n",
                 safe_cmd, best);
    } else {
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Unknown command: \"%s\"\r\n"
                 "Run \"help\" to list commands.\r\n",
                 safe_cmd);
    }
    write_str(s_out_buf);
    return 1;
}

static void register_console_commands(void)
{
    s_cmd_registry_count = 0U;

    s_help_args.cmd = arg_str0(NULL, NULL, "[cmd]", "Optional command name");
    s_help_args.end = arg_end(1);

    s_qmark_args.cmd = arg_str0(NULL, NULL, "[cmd]", "Optional command name");
    s_qmark_args.end = arg_end(1);

    s_save_args.no_restart = arg_lit0(NULL, "no-restart", "Commit to NVS without rebooting");
    s_save_args.end = arg_end(1);

    s_discard_args.end = arg_end(1);

    for (size_t i = 0; i < sizeof(k_core_cmds) / sizeof(k_core_cmds[0]); i++) {
        console_register_cmd(&k_core_cmds[i]);
    }
    console_net_register_commands();
    console_diag_register_commands();
    console_radio_register_commands();

    for (size_t i = 0; i < s_cmd_registry_count; i++) {
        const dks_cmd_desc_t *desc = s_cmd_registry[i];
#ifndef CONFIG_DKS_ENABLE_WIRELESS
        if (desc->wireless_only) {
            continue;
        }
#endif
        bool hide_esp_help = (strcmp(desc->name, "help") == 0 || strcmp(desc->name, "?") == 0);
        const esp_console_cmd_t cmd = {
            .command = desc->name,
            .help = hide_esp_help ? NULL : desc->summary,
            .hint = NULL,
            .func = desc->func,
            .argtable = desc->argtable,
        };
        (void)esp_console_cmd_register(&cmd);
    }
}

static void handle_ndjson_line(int in_fd)
{
    size_t len = 0U;
    s_line_buf[len++] = '{';
    bool overflow = false;
    int64_t deadline_us = esp_timer_get_time() + 5000000LL;

    while (esp_timer_get_time() < deadline_us) {
        (void)esp_task_wdt_reset();
        uint8_t c = 0;
        if (!select_read_byte(in_fd, &c, 5000U)) {
            continue;
        }
        if (c == '\r' || c == '\n') {
            s_prev_cr = (c == '\r');
            break;
        }
        if (len < CONSOLE_NDJSON_MAX) {
            s_line_buf[len++] = (char)c;
        } else {
            overflow = true;
        }
    }

    if (overflow) {
        mbedtls_platform_zeroize(s_line_buf, sizeof(s_line_buf));
        write_str("{\"ok\":false,\"error\":\"request_too_large\"}\r\n");
        return;
    }

    s_line_buf[len] = '\0';
    if (prov_mgr_handle_json(PROV_CARRIER_UART, s_line_buf, s_resp_buf, sizeof(s_resp_buf) - 2U) != ESP_OK) {
        snprintf(s_resp_buf, sizeof(s_resp_buf) - 2U, "{\"ok\":false,\"error\":\"internal_error\"}");
    }
    mbedtls_platform_zeroize(s_line_buf, sizeof(s_line_buf));
    size_t rlen = strlen(s_resp_buf);
    s_resp_buf[rlen++] = '\n';
    s_resp_buf[rlen] = '\0';
    write_str(s_resp_buf);
}

static void console_task(void *arg)
{
    (void)arg;

    bool wdt_subscribed = (esp_task_wdt_add(NULL) == ESP_OK);
    (void)wdt_subscribed;

    int in_fd = fileno(stdin);

    while (true) {
        (void)esp_task_wdt_reset();

        uint8_t ch = 0;
        if (!select_read_byte(in_fd, &ch, 5000U)) {
            continue;
        }

        if (ch == '\n' && s_prev_cr) {
            s_prev_cr = false;
            continue;
        }
        s_prev_cr = (ch == '\r');

        if (ch == '\r' || ch == '\n') {
            write_str("\r\n");
            write_str(console_prompt());
            continue;
        }

        if (ch == '{') {
            handle_ndjson_line(in_fd);
            continue;
        }

        s_peek_ch = ch;
        s_has_peek = true;
        s_probe_skip = true;
        s_dsr_deadline_us = esp_timer_get_time() + 500000LL;
        s_replay_len = 0U;
        s_replay_pos = 0U;

        write_str("\r");
        char *line = linenoise(console_prompt());

        s_has_peek = false;
        s_probe_skip = false;
        s_dsr_deadline_us = 0;
        s_replay_len = 0U;
        s_replay_pos = 0U;
        s_prev_cr = true;

        if (line != NULL) {
            if (line[0] != '\0') {
                linenoiseHistoryAdd(line);
                int ret = 0;
                esp_err_t err = esp_console_run(line, &ret);
                if (err == ESP_ERR_NOT_FOUND) {
                    char tok[32];
                    const char *p = line;
                    while (*p == ' ' || *p == '\t') {
                        p++;
                    }
                    size_t n = 0U;
                    while (p[n] != '\0' && p[n] != ' ' && p[n] != '\t' && n < sizeof(tok) - 1U) {
                        tok[n] = p[n];
                        n++;
                    }
                    tok[n] = '\0';

                    char safe_tok[32];
                    (void)dks_display_sanitize(tok, safe_tok, sizeof(safe_tok));
                    const char *best = suggest_closest_cmd(tok);
                    if (best != NULL) {
                        snprintf(s_out_buf, sizeof(s_out_buf),
                                 "Unknown command: \"%s\"\r\n"
                                 "Did you mean: \"%s\"?\r\n"
                                 "Run \"help\" to list commands.\r\n",
                                 safe_tok, best);
                    } else {
                        snprintf(s_out_buf, sizeof(s_out_buf),
                                 "Unknown command: \"%s\"\r\n"
                                 "Run \"help\" to list commands.\r\n",
                                 safe_tok);
                    }
                    write_str(s_out_buf);
                } else if (err != ESP_OK && err != ESP_ERR_INVALID_ARG) {
                    snprintf(s_out_buf, sizeof(s_out_buf), "error: %s\r\n", esp_err_to_name(err));
                    write_str(s_out_buf);
                }

                if (console_has_staged_changes()) {
                    const char *p = line;
                    while (*p == ' ' || *p == '\t') {
                        p++;
                    }
                    size_t n = 0U;
                    while (p[n] != '\0' && p[n] != ' ' && p[n] != '\t') {
                        n++;
                    }
                    bool is_save_or_discard =
                        (n == 4U && strncasecmp(p, "save", 4U) == 0) ||
                        (n == 7U && strncasecmp(p, "discard", 7U) == 0);
                    if (!is_save_or_discard) {
                        write_str("Unsaved changes — run \"save\" to commit.\r\n");
                    }
                }
            }
            linenoiseFree(line);
        }
        write_str(console_prompt());
    }
}


esp_err_t console_init(void)
{
    esp_err_t sync_err = console_radio_init_sync();
    if (sync_err != ESP_OK) {
        return sync_err;
    }

    if (!uart_is_driver_installed(CONSOLE_UART)) {
        esp_err_t err = uart_driver_install(CONSOLE_UART, 2048, 1024, 0, NULL, 0);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "uart_driver_install(UART0) failed: %s", esp_err_to_name(err));
            return err;
        }
    }
    (void)uart_set_rx_full_threshold(CONSOLE_UART, 1);
    uart_vfs_dev_port_set_rx_line_endings(CONSOLE_UART, ESP_LINE_ENDINGS_CR);
    uart_vfs_dev_port_set_tx_line_endings(CONSOLE_UART, ESP_LINE_ENDINGS_CRLF);

    fflush(stdout);
    fsync(fileno(stdout));
    uart_vfs_dev_use_driver(CONSOLE_UART);
    (void)setvbuf(stdin, NULL, _IONBF, 0);
    (void)setvbuf(stdout, NULL, _IONBF, 0);

    esp_console_config_t console_cfg = ESP_CONSOLE_CONFIG_DEFAULT();
    console_cfg.max_cmdline_length = CONSOLE_LINE_MAX;
    console_cfg.max_cmdline_args = 32;
    esp_err_t err = esp_console_init(&console_cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_console_init failed: %s", esp_err_to_name(err));
        return err;
    }

    linenoiseSetMultiLine(0);
    linenoiseSetDumbMode(0);
    linenoiseHistorySetMaxLen(32);
    linenoiseSetCompletionCallback(&esp_console_get_completion);
    linenoiseSetHintsCallback(NULL);
    linenoiseAllowEmpty(true);
    (void)linenoiseSetMaxLineLen(CONSOLE_LINE_MAX);
    linenoiseSetReadFunction(console_linenoise_read);

    register_console_commands();

    if (xTaskCreate(console_task, "console", 12288, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "USB-C UART0 console ready (115200 8N1, esp_console + linenoise)");
    return ESP_OK;
}

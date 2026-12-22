#include "console_internal.h"
#include "dks_url_host.h"

/* Wave F11 (CC-11, CC-12, DC-24): static buffers & one-slot hand-over (off 8 KB console stack) */
typedef enum {
    LOGIN_EXPECT_NONE = 0,
    LOGIN_EXPECT_CHALLENGE,
    LOGIN_EXPECT_RESULT,
    LOGIN_EXPECT_ASSIGN_RESULT,
} login_expect_t;

typedef enum {
    LOGIN_EVT_NONE = 0,
    LOGIN_EVT_CHALLENGE,
    LOGIN_EVT_RESULT,
    LOGIN_EVT_ASSIGN_RESULT,
    LOGIN_EVT_DISCONNECTED,
} login_evt_t;

typedef enum {
    LOGIN_WAIT_OK = 0,
    LOGIN_WAIT_CANCELLED,
    LOGIN_WAIT_TIMEOUT,
} login_wait_status_t;

static SemaphoreHandle_t s_login_mutex = NULL;
static SemaphoreHandle_t s_login_sem = NULL;
static uint32_t s_login_seq = 0U;
static uint32_t s_login_active_id = 0U;
static login_expect_t s_login_expect = LOGIN_EXPECT_NONE;
static login_evt_t s_login_event = LOGIN_EVT_NONE;
static dks_console_auth_challenge_t s_ws_rx_challenge;
static dks_console_auth_result_t s_ws_rx_result;
static dks_console_gate_assign_result_t s_ws_rx_assign_result;
static dks_console_auth_challenge_t s_console_challenge;
static dks_console_auth_result_t s_console_result;
static dks_console_gate_assign_result_t s_console_assign_result;
static dks_menu_gate_t s_menu_gates[DKS_MENU_MAX_GATES];
static char s_menu_render_buf[4096];


static void print_radio_usage(void)
{
    write_str(
        "radio - Inspect USB radio stick or run AT commands\r\n\r\n"
        "USAGE\r\n"
        "  radio\r\n"
        "  radio at <cmd...>\r\n"
        "  radio recover\r\n"
        "  radio e220 read\r\n"
        "  radio e220 preset doorking [channel] [key]\r\n\r\n"
        "E220 (DSD TECH SH-L1A) commands need the stick's switch in Config mode.\r\n"
        "Preset doorking: 19200 8N1, 19.2 Kbps air rate, 200 B packets, max power,\r\n"
        "transparent mode, no RSSI. Key is kept unless [key] (0..65535) is given.\r\n\r\n"
        "EXAMPLES\r\n"
        "  radio\r\n"
        "  radio at ATI\r\n"
        "  radio recover\r\n"
        "  radio e220 read\r\n"
        "  radio e220 preset doorking 23\r\n");
}


static void print_login_usage(void)
{
    write_str(
        "login - Sign in via device code and assign bridge to a gate\r\n\r\n"
        "USAGE\r\n"
        "  login\r\n\r\n"
        "EXAMPLES\r\n"
        "  login\r\n"
        "  server\r\n");
}


/* ---------------- radio ---------------- */

static void cmd_radio_show(void)
{
    usb_host_status_t usb;
    usb_serial_host_get_status(&usb);

    const char *prof_ver = dks_at_profile_validate(dks_at_profile_default()) ? "verified" : "unverified";

    snprintf(s_out_buf, sizeof(s_out_buf),
             "Radio State:      %s\r\n"
             "Update Mode:      %s\r\n"
             "Profile:          %s\r\n"
             "USB Connected:    %s (VID:PID=%04X:%04X)\r\n"
             "Line Rate:        %" PRIu32 " 8N1\r\n",
             radio_txn_get_state_str(),
             radio_txn_is_update_mode() ? "yes" : "no",
             prof_ver,
             usb.connected ? "yes" : "no",
             (unsigned)usb.vid,
             (unsigned)usb.pid,
             usb.baud_rate);
    write_str(s_out_buf);
}

static const char *rct_err_sentence(dks_rct_err_t err)
{
    switch (err) {
    case DKS_RCT_ERR_PROFILE_UNVERIFIED:
        return "Radio AT profile is not verified on this firmware.";
    case DKS_RCT_ERR_SERIAL_UNAVAILABLE:
        return "USB radio stick is not connected.";
    case DKS_RCT_ERR_COMMAND_REJECTED:
        return "AT command rejected by grammar or time budget.";
    case DKS_RCT_ERR_UPDATE_MODE:
        return "Radio stick is in firmware update mode; power-cycle the stick.";
    case DKS_RCT_ERR_LINE_BUSY:
        return "Serial line was active recently; wait 10-60 s and retry.";
    case DKS_RCT_ERR_SESSION_OPEN:
        return "A board session is open; try again when it ends.";
    case DKS_RCT_ERR_BUSY:
        return "Radio or restart is busy; try again in a few seconds.";
    case DKS_RCT_ERR_NO_ENTRY_REPLY:
        return "Radio stick did not confirm AT mode entry.";
    case DKS_RCT_ERR_NO_REPLY:
        return "Radio stick did not reply to command.";
    case DKS_RCT_ERR_BAD_REPLY:
        return "Radio stick returned an unrecognized reply.";
    case DKS_RCT_ERR_USB_DISCONNECTED:
        return "USB radio stick disconnected during transaction.";
    case DKS_RCT_ERR_INVALID_ARG:
        return "Invalid radio transaction arguments.";
    default:
        return "Internal radio transaction error.";
    }
}

static void write_sanitized_reply(const char *reply)
{
    char seg[96];
    const char *p = reply;
    while (*p != '\0') {
        size_t n = 0U;
        while (p[n] != '\0' && p[n] != '\n' && n < sizeof(seg) - 1U) {
            n++;
        }
        char raw[sizeof(seg)];
        memcpy(raw, p, n);
        raw[n] = '\0';
        (void)dks_display_sanitize(raw, seg, sizeof(seg));
        write_str(seg);
        p += n;
        if (*p == '\n') {
            write_str("\r\n");
            p++;
        }
    }
    write_str("\r\n");
}

static void print_rct_results(const dks_at_txn_result_t *res)
{
    for (size_t i = 0; i < res->results_count; i++) {
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "[%s] %s%s\r\n",
                 res->results[i].cmd,
                 res->results[i].ok ? "OK" : "ERR",
                 res->results[i].truncated ? " (truncated)" : "");
        write_str(s_out_buf);
        write_sanitized_reply(res->results[i].reply);
    }
}

static void cmd_radio_txn(const char *const *cmds, size_t count)
{
    static dks_at_txn_result_t s_rct_res;
    (void)log_ring_set_dialog_active(true);

    dks_rct_err_t err = radio_txn_run(cmds, count, true, &s_rct_res);

    if (err != DKS_RCT_OK) {
        if ((err == DKS_RCT_ERR_NO_REPLY || err == DKS_RCT_ERR_BAD_REPLY) &&
            s_rct_res.results_count > 0U) {
            print_rct_results(&s_rct_res);
        }
        if (err == DKS_RCT_ERR_COMMAND_REJECTED) {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "error: %s: %s (index=%u)\r\n",
                     dks_rct_err_code(err), rct_err_sentence(err),
                     (unsigned)s_rct_res.bad_index);
        } else {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "error: %s: %s (radio=%s)\r\n",
                     dks_rct_err_code(err), rct_err_sentence(err),
                     dks_radio_state_str(s_rct_res.radio_state));
        }
        write_str(s_out_buf);
    } else {
        print_rct_results(&s_rct_res);
        snprintf(s_out_buf, sizeof(s_out_buf), "Radio State: %s\r\n",
                 dks_radio_state_str(s_rct_res.radio_state));
        write_str(s_out_buf);
    }

    uint32_t held = log_ring_set_dialog_active(false);
    if (held > 0U) {
        snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
        write_str(s_out_buf);
    }
}

static const char *e220_err_sentence(const char *code)
{
    if (strcmp(code, "e220_readback_failed") == 0) {
        return "the stick accepted the write, but its settings could not be read back";
    }
    if (strcmp(code, "e220_no_reply") == 0) {
        return "no reply from the E220 module; flip the SH-L1A switch to Config mode and retry";
    }
    if (strcmp(code, "session_open") == 0) {
        return "a serial session is open; close it first";
    }
    if (strcmp(code, "busy") == 0) {
        return "the USB serial port is busy";
    }
    if (strcmp(code, "usb_disconnected") == 0) {
        return "no USB radio stick connected";
    }
    if (strcmp(code, "restart_pending") == 0) {
        return "a restart or OTA update is pending";
    }
    return "E220 operation failed";
}

static void print_e220_cfg(const dks_e220_cfg_t *c)
{
    static const unsigned k_baud[8] = { 1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200 };
    static const char *const k_par[4] = { "8N1", "8O1", "8E1", "8N1" };
    static const unsigned k_pkt[4] = { 200, 128, 64, 32 };
    static const unsigned k_wor[8] = { 500, 1000, 1500, 2000, 2500, 3000, 3500, 4000 };
    uint32_t khz = dks_e220_freq_khz(c->band_code, c->dev_type, c->channel);
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Model:        %s (fw %s, v%u.%u, cap %u dBm)\r\n"
             "Address:      %u\r\n"
             "UART:         %u %s\r\n"
             "Air rate idx: %u\r\n"
             "Packet size:  %u B\r\n"
             "Channel:      %u (%u.%03u MHz)\r\n"
             "Power idx:    %u\r\n"
             "Ch. RSSI:     %s\r\n"
             "RSSI byte:    %s\r\n"
             "Mode:         %s\r\n"
             "LBT:          %s\r\n"
             "WOR:          %s, %u ms\r\n"
             "Key:          %s\r\n",
             c->dev_type[0] ? c->dev_type : "unknown", c->fw_code[0] ? c->fw_code : "unknown",
             (unsigned)c->ver_major, (unsigned)c->ver_minor, (unsigned)c->cap_dbm,
             (unsigned)c->address,
             k_baud[c->baud_idx & 7U], k_par[c->parity_idx & 3U],
             (unsigned)c->air_rate_idx,
             k_pkt[c->packet_size_idx & 3U],
             (unsigned)c->channel, (unsigned)(khz / 1000U), (unsigned)(khz % 1000U),
             (unsigned)c->power_idx,
             c->channel_rssi ? "on" : "off",
             c->rssi_byte ? "on" : "off",
             c->fixed_mode ? "fixed" : "transparent",
             c->lbt ? "on" : "off",
             c->wor_tx ? "transmit" : "receive", k_wor[c->wor_cycle_idx & 7U],
             c->key != 0U ? "set" : "not set");
    write_str(s_out_buf);
}

static int cmd_radio_e220(int nargs, const char *const *args)
{
    static dks_e220_cfg_t s_e220_cfg;
    static dks_e220_cfg_t s_e220_out;
    char err[24];
    bool is_read = (nargs >= 1 && strcasecmp(args[0], "read") == 0);
    bool is_preset = (nargs >= 2 && nargs <= 4 && strcasecmp(args[0], "preset") == 0 &&
                      strcasecmp(args[1], "doorking") == 0);
    if ((is_read && nargs != 1) || (!is_read && !is_preset)) {
        print_radio_usage();
        return 1;
    }

    bool has_channel = false;
    bool has_key = false;
    unsigned long ch = 0;
    unsigned long key = 0;
    char *end = NULL;
    if (is_preset && nargs >= 3) {
        ch = strtoul(args[2], &end, 10);
        if (end == args[2] || *end != '\0' || ch > 255UL) {
            write_str("error: channel must be 0..255\r\n");
            return 1;
        }
        has_channel = true;
    }
    if (is_preset && nargs == 4) {
        key = strtoul(args[3], &end, 10);
        if (end == args[3] || *end != '\0' || key > 65535UL) {
            write_str("error: key must be 0..65535\r\n");
            return 1;
        }
        has_key = true;
    }

    (void)log_ring_set_dialog_active(true);
    int rc = 0;
    esp_err_t r = radio_txn_e220_read(&s_e220_cfg, err, sizeof(err));
    if (r == ESP_OK && is_preset) {
        dks_e220_apply_doorking_preset(&s_e220_cfg);
        if (has_channel) {
            s_e220_cfg.channel = (uint8_t)ch;
        }
        if (has_key) {
            s_e220_cfg.key = (uint16_t)key;
        }
        r = radio_txn_e220_write(&s_e220_cfg, !has_key, &s_e220_out, err, sizeof(err));
        if (r == ESP_OK) {
            write_str("E220 configured with the DoorKing preset:\r\n");
            print_e220_cfg(&s_e220_out);
        }
    } else if (r == ESP_OK) {
        print_e220_cfg(&s_e220_cfg);
    }
    if (r != ESP_OK) {
        snprintf(s_out_buf, sizeof(s_out_buf), "error: %s: %s\r\n", err, e220_err_sentence(err));
        write_str(s_out_buf);
        rc = 1;
    }
    mbedtls_platform_zeroize(&s_e220_cfg, sizeof(s_e220_cfg));
    mbedtls_platform_zeroize(&s_e220_out, sizeof(s_e220_out));
    uint32_t held = log_ring_set_dialog_active(false);
    if (held > 0U) {
        snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
        write_str(s_out_buf);
    }
    return rc;
}

static struct {
    struct arg_str *sub;
    struct arg_str *cmds;
    struct arg_end *end;
} s_radio_args;

static int cmd_radio_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_radio_usage();
        return 0;
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_radio_args);
    if (nerrors != 0) {
        print_radio_usage();
        return 1;
    }

    if (s_radio_args.sub->count == 0) {
        cmd_radio_show();
        return 0;
    }

    const char *sub = s_radio_args.sub->sval[0];
    if (strcasecmp(sub, "recover") == 0) {
        if (s_radio_args.cmds->count > 0) {
            print_radio_usage();
            return 1;
        }
        cmd_radio_txn(NULL, 0);
        return 0;
    }

    if (strcasecmp(sub, "e220") == 0) {
        return cmd_radio_e220(s_radio_args.cmds->count, s_radio_args.cmds->sval);
    }

    if (strcasecmp(sub, "at") == 0) {
        if (s_radio_args.cmds->count == 0) {
            print_radio_usage();
            return 1;
        }
        const char *ptrs[DKS_AT_MAX_CMDS] = { NULL };
        size_t cnt = (size_t)s_radio_args.cmds->count;
        if (cnt > DKS_AT_MAX_CMDS) {
            cnt = DKS_AT_MAX_CMDS;
        }
        for (size_t i = 0; i < cnt; i++) {
            ptrs[i] = s_radio_args.cmds->sval[i];
        }
        cmd_radio_txn(ptrs, cnt);
        return 0;
    }

    static const char *const k_radio_subs[] = { "at", "recover", "e220" };
    print_unknown_subcmd("radio", sub, k_radio_subs, sizeof(k_radio_subs) / sizeof(k_radio_subs[0]));
    return 1;
}


/* ---------------- login (raw arrow-key gate menu) ---------------- */

static void login_arm(uint32_t id, login_expect_t expect)
{
    if (!s_login_mutex || !s_login_sem) {
        return;
    }
    xSemaphoreTake(s_login_mutex, portMAX_DELAY);
    s_login_active_id = id;
    s_login_expect = expect;
    s_login_event = LOGIN_EVT_NONE;
    (void)xSemaphoreTake(s_login_sem, 0);
    xSemaphoreGive(s_login_mutex);
}

static void login_disarm(void)
{
    if (!s_login_mutex) {
        return;
    }
    xSemaphoreTake(s_login_mutex, portMAX_DELAY);
    s_login_active_id = 0U;
    s_login_expect = LOGIN_EXPECT_NONE;
    s_login_event = LOGIN_EVT_NONE;
    xSemaphoreGive(s_login_mutex);
}

void console_on_ws_console_auth_message(const char *msg_type, const char *json_str)
{
    if (!s_login_mutex || !s_login_sem || !msg_type || !json_str) {
        return;
    }

    xSemaphoreTake(s_login_mutex, portMAX_DELAY);
    if (s_login_active_id == 0U || s_login_event != LOGIN_EVT_NONE) {
        xSemaphoreGive(s_login_mutex);
        return;
    }

    if (strcmp(msg_type, "console_auth_challenge") == 0 &&
        s_login_expect == LOGIN_EXPECT_CHALLENGE) {
        if (dks_proto_parse_console_auth_challenge(json_str, &s_ws_rx_challenge) &&
            s_ws_rx_challenge.id == s_login_active_id) {
            s_login_event = LOGIN_EVT_CHALLENGE;
            xSemaphoreGive(s_login_sem);
        }
    } else if (strcmp(msg_type, "console_auth_result") == 0 &&
               s_login_expect == LOGIN_EXPECT_RESULT) {
        if (dks_proto_parse_console_auth_result(json_str, &s_ws_rx_result) &&
            s_ws_rx_result.id == s_login_active_id) {
            s_login_event = LOGIN_EVT_RESULT;
            xSemaphoreGive(s_login_sem);
        }
    } else if (strcmp(msg_type, "console_gate_assign_result") == 0 &&
               s_login_expect == LOGIN_EXPECT_ASSIGN_RESULT) {
        if (dks_proto_parse_console_gate_assign_result(json_str, &s_ws_rx_assign_result) &&
            s_ws_rx_assign_result.id == s_login_active_id) {
            s_login_event = LOGIN_EVT_ASSIGN_RESULT;
            xSemaphoreGive(s_login_sem);
        }
    }
    xSemaphoreGive(s_login_mutex);
}

void console_on_ws_disconnect(void)
{
    if (!s_login_mutex || !s_login_sem) {
        return;
    }
    xSemaphoreTake(s_login_mutex, portMAX_DELAY);
    if (s_login_active_id != 0U && s_login_event == LOGIN_EVT_NONE) {
        s_login_event = LOGIN_EVT_DISCONNECTED;
        xSemaphoreGive(s_login_sem);
    }
    xSemaphoreGive(s_login_mutex);
}

static bool take_login_event_locked(login_expect_t next_expect, login_evt_t *out_evt)
{
    if (xSemaphoreTake(s_login_sem, 0) != pdTRUE) {
        return false;
    }
    xSemaphoreTake(s_login_mutex, portMAX_DELAY);
    login_evt_t evt = s_login_event;
    s_login_event = LOGIN_EVT_NONE;
    if (evt == LOGIN_EVT_CHALLENGE) {
        s_console_challenge = s_ws_rx_challenge;
        s_login_expect = next_expect;
    } else if (evt == LOGIN_EVT_RESULT) {
        s_console_result = s_ws_rx_result;
        s_login_expect = next_expect;
    } else if (evt == LOGIN_EVT_ASSIGN_RESULT) {
        s_console_assign_result = s_ws_rx_assign_result;
        s_login_expect = next_expect;
    } else {
        s_login_expect = LOGIN_EXPECT_NONE;
    }
    xSemaphoreGive(s_login_mutex);
    *out_evt = evt;
    return evt != LOGIN_EVT_NONE;
}

static login_wait_status_t wait_login_event(
    uint32_t timeout_s,
    login_expect_t next_expect,
    login_evt_t *out_evt)
{
    int64_t deadline_us = esp_timer_get_time() + ((int64_t)timeout_s * 1000000LL);
    *out_evt = LOGIN_EVT_NONE;
    dks_menu_parser_t parser;
    dks_menu_parser_init(&parser);

    while (true) {
        (void)esp_task_wdt_reset();

        if (take_login_event_locked(next_expect, out_evt)) {
            return LOGIN_WAIT_OK;
        }

        if (!ws_bridge_is_connected()) {
            *out_evt = LOGIN_EVT_DISCONNECTED;
            return LOGIN_WAIT_OK;
        }

        if (esp_timer_get_time() >= deadline_us) {
            return LOGIN_WAIT_TIMEOUT;
        }

        uint8_t ch = 0U;
        int n = uart_read_bytes(CONSOLE_UART, &ch, 1, pdMS_TO_TICKS(50));
        uint64_t now_ms = (uint64_t)(esp_timer_get_time() / 1000LL);
        dks_menu_key_t key = (n > 0)
            ? dks_menu_parser_feed(&parser, ch, now_ms)
            : dks_menu_parser_tick(&parser, now_ms);
        if (key == DKS_MENU_KEY_CANCEL) {
            return LOGIN_WAIT_CANCELLED;
        }

        if (take_login_event_locked(next_expect, out_evt)) {
            return LOGIN_WAIT_OK;
        }
    }
}

static void render_gate_menu(size_t gate_count, size_t selected, size_t hidden_gates)
{
    if (dks_menu_render(s_menu_gates, gate_count, selected,
                        DKS_MENU_DEFAULT_WINDOW_ROWS,
                        s_menu_render_buf, sizeof(s_menu_render_buf))) {
        write_str(s_menu_render_buf);
        if (hidden_gates > 0U) {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "(%u more gates not shown)\r\n",
                     (unsigned)hidden_gates);
            write_str(s_out_buf);
        }
    }
}

static bool run_gate_menu(size_t gate_count, size_t hidden_gates, size_t *out_selected)
{
    size_t selected = 0U;
    for (size_t i = 0U; i < gate_count; i++) {
        if (s_menu_gates[i].is_current) {
            selected = i;
            break;
        }
    }

    render_gate_menu(gate_count, selected, hidden_gates);

    dks_menu_parser_t parser;
    dks_menu_parser_init(&parser);

    while (true) {
        (void)esp_task_wdt_reset();

        if (!ws_bridge_is_connected()) {
            write_str("\r\nDisconnected from server.\r\n");
            return false;
        }

        uint8_t byte = 0U;
        int n = uart_read_bytes(CONSOLE_UART, &byte, 1, pdMS_TO_TICKS(50));
        uint64_t now_ms = (uint64_t)(esp_timer_get_time() / 1000LL);

        dks_menu_key_t key = (n > 0)
            ? dks_menu_parser_feed(&parser, byte, now_ms)
            : dks_menu_parser_tick(&parser, now_ms);

        switch (key) {
        case DKS_MENU_KEY_UP:
            selected = dks_menu_move_up(selected, gate_count);
            render_gate_menu(gate_count, selected, hidden_gates);
            break;
        case DKS_MENU_KEY_DOWN:
            selected = dks_menu_move_down(selected, gate_count);
            render_gate_menu(gate_count, selected, hidden_gates);
            break;
        case DKS_MENU_KEY_CANCEL:
            write_str("\r\nCancelled.\r\n");
            return false;
        case DKS_MENU_KEY_ENTER:
            *out_selected = selected;
            return true;
        case DKS_MENU_KEY_SELECT_NUM:
            if (parser.selected_num >= 1U && parser.selected_num <= gate_count) {
                *out_selected = (size_t)(parser.selected_num - 1U);
                return true;
            }
            render_gate_menu(gate_count, selected, hidden_gates);
            write_str("\r\nInvalid selection.\r\n");
            break;
        case DKS_MENU_KEY_NONE:
        default:
            break;
        }
    }
}

static struct {
    struct arg_end *end;
} s_login_args;

static int cmd_login_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("login");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_login_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_login_args.end, argv[0]);
        return 1;
    }

    if (!ws_bridge_is_connected()) {
        bridge_config_t cfg;
        config_store_get(&cfg);
        bool has_server = (cfg.server_host[0] != '\0');
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        if (!has_server) {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "Offline: no server host configured. Run 'server set <host>' first"
                     " (connects to wss://<host>%s).\r\n", BRIDGE_DEFAULT_PATH);
            write_str(s_out_buf);
        } else {
            write_str("Offline: server sign-in unavailable (local settings still work without sign-in)\r\n");
        }
        return 0;
    }

    (void)log_ring_set_dialog_active(true);

    if (++s_login_seq == 0U) {
        s_login_seq = 1U;
    }
    uint32_t id = s_login_seq;
    login_arm(id, LOGIN_EXPECT_CHALLENGE);

    if (ws_bridge_send_console_auth_start(id) != ESP_OK) {
        write_str("error: failed to send console_auth_start\r\n");
        goto cleanup;
    }

    write_str("Requesting sign-in code...\r\n");

    login_evt_t evt = LOGIN_EVT_NONE;
    login_wait_status_t wst = wait_login_event(15U, LOGIN_EXPECT_RESULT, &evt);
    if (wst == LOGIN_WAIT_CANCELLED) {
        write_str("Cancelled.\r\n");
        goto cleanup;
    }
    if (wst == LOGIN_WAIT_TIMEOUT) {
        write_str("error: timed out waiting for sign-in challenge.\r\n");
        goto cleanup;
    }
    if (evt == LOGIN_EVT_DISCONNECTED) {
        write_str("Disconnected from server.\r\n");
        goto cleanup;
    }
    if (evt != LOGIN_EVT_CHALLENGE) {
        write_str("error: unexpected response.\r\n");
        goto cleanup;
    }

    uint32_t wait_s = s_console_challenge.expires_in_s;
    if (wait_s == 0U) {
        wait_s = 300U;
    } else if (wait_s > 600U) {
        wait_s = 600U;
    }

    snprintf(s_out_buf, sizeof(s_out_buf),
             "Open: %s\r\n"
             "Code: %s (expires in %" PRIu32 " s)\r\n"
             "Waiting for approval (press Esc, q, or Ctrl-C to cancel)...\r\n",
             s_console_challenge.url,
             s_console_challenge.code,
             wait_s);
    write_str(s_out_buf);

    wst = wait_login_event(wait_s, LOGIN_EXPECT_NONE, &evt);
    if (wst == LOGIN_WAIT_CANCELLED) {
        write_str("Cancelled.\r\n");
        goto cleanup;
    }
    if (wst == LOGIN_WAIT_TIMEOUT) {
        write_str("Sign-in expired.\r\n");
        goto cleanup;
    }
    if (evt == LOGIN_EVT_DISCONNECTED) {
        write_str("Disconnected from server.\r\n");
        goto cleanup;
    }
    if (evt != LOGIN_EVT_RESULT) {
        write_str("error: unexpected response.\r\n");
        goto cleanup;
    }

    if (!s_console_result.ok) {
        snprintf(s_out_buf, sizeof(s_out_buf), "Sign-in %s.\r\n",
                 s_console_result.error[0] ? s_console_result.error : s_console_result.status);
        write_str(s_out_buf);
        goto cleanup;
    }

    snprintf(s_out_buf, sizeof(s_out_buf), "Signed in as %s.\r\n",
             s_console_result.username[0] ? s_console_result.username : "operator");
    write_str(s_out_buf);

    size_t gate_count = s_console_result.gate_count;
    if (gate_count > DKS_MENU_MAX_GATES) {
        gate_count = DKS_MENU_MAX_GATES;
    }
    for (size_t i = 0U; i < gate_count; i++) {
        s_menu_gates[i] = s_console_result.gates[i];
    }
    size_t hidden_gates = (s_console_result.gates_truncated &&
                           s_console_result.total_gates > gate_count)
        ? (s_console_result.total_gates - gate_count)
        : 0U;
    login_disarm();

    if (gate_count == 0U) {
        write_str("No gates available for this account.\r\n");
        goto cleanup;
    }

    size_t selected = 0U;
    if (!run_gate_menu(gate_count, hidden_gates, &selected)) {
        goto cleanup;
    }

    write_str("\r\nAssigning bridge...\r\n");
    if (++s_login_seq == 0U) {
        s_login_seq = 1U;
    }
    uint32_t assign_id = s_login_seq;
    login_arm(assign_id, LOGIN_EXPECT_ASSIGN_RESULT);

    if (ws_bridge_send_console_gate_assign(assign_id, s_menu_gates[selected].phone) != ESP_OK) {
        write_str("error: failed to send console_gate_assign\r\n");
        goto cleanup;
    }

    wst = wait_login_event(15U, LOGIN_EXPECT_NONE, &evt);
    if (wst == LOGIN_WAIT_CANCELLED) {
        write_str("Cancelled (request may still complete on server).\r\n");
        goto cleanup;
    }
    if (wst == LOGIN_WAIT_TIMEOUT) {
        write_str("error: timed out waiting for gate assignment result.\r\n");
        goto cleanup;
    }
    if (evt == LOGIN_EVT_DISCONNECTED) {
        write_str("Disconnected from server.\r\n");
        goto cleanup;
    }
    if (evt != LOGIN_EVT_ASSIGN_RESULT) {
        write_str("error: unexpected response.\r\n");
        goto cleanup;
    }

    if (s_console_assign_result.ok) {
        const char *gname = s_console_assign_result.gate_name[0]
            ? s_console_assign_result.gate_name : s_menu_gates[selected].name;
        const char *gphone = s_console_assign_result.gate_phone[0]
            ? s_console_assign_result.gate_phone : s_menu_gates[selected].phone;
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Assigned to \"%s\" (%s). Audit logged.\r\n",
                 gname, gphone);
        write_str(s_out_buf);
    } else {
        snprintf(s_out_buf, sizeof(s_out_buf), "error: %s\r\n",
                 s_console_assign_result.error[0] ? s_console_assign_result.error : "assign_failed");
        write_str(s_out_buf);
    }

cleanup:
    login_disarm();
    uint32_t held = log_ring_set_dialog_active(false);
    if (held > 0U) {
        snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
        write_str(s_out_buf);
    }
    return 0;
}

/* ---------------- Registration & NDJSON / linenoise dual-mode task ---------------- */



static const dks_cmd_desc_t k_radio_cmds[] = {
    { "radio", "Radio & Cloud", "USB radio status and AT commands", print_radio_usage, cmd_radio_fn, &s_radio_args, false },
    { "login", "Radio & Cloud", "Sign in and assign a gate",        print_login_usage, cmd_login_fn, &s_login_args, false },
};

esp_err_t console_radio_init_sync(void)
{
    if (!s_login_mutex) {
        s_login_mutex = xSemaphoreCreateMutex();
        if (!s_login_mutex) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (!s_login_sem) {
        s_login_sem = xSemaphoreCreateBinary();
        if (!s_login_sem) {
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

void console_radio_register_commands(void)
{
    s_radio_args.sub = arg_str0(NULL, NULL, "<at|recover|e220>", "Subcommand");
    s_radio_args.cmds = arg_strn(NULL, NULL, "<cmd>", 0, DKS_AT_MAX_CMDS, "AT command(s)");
    s_radio_args.end = arg_end(2);

    s_login_args.end = arg_end(1);

    for (size_t i = 0; i < sizeof(k_radio_cmds) / sizeof(k_radio_cmds[0]); i++) {
        console_register_cmd(&k_radio_cmds[i]);
    }
}

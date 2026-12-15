#include "console.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <fcntl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "sdkconfig.h"
#include "argtable3/argtable3.h"
#include "bridge_proto.h"
#include "clock_trust.h"
#include "config_store.h"
#include "device_identity.h"
#include "diag.h"
#include "dks_at_profile.h"
#include "dks_cfg_validate.h"
#include "dks_e220.h"
#include "dks_console_menu.h"
#include "dks_proto_msg.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "dks_clock_floor.h"
#include "dks_url_host.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_task_wdt.h"
#include "esp_tls.h"
#include "esp_timer.h"
#include "eth_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "linenoise/linenoise.h"
#include "log_ring.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "mbedtls/platform_util.h"
#include "net_diag.h"
#include "net_watchdog.h"
#include "nvs.h"
#include "ota_mgr.h"
#include "prov_mgr.h"
#include "radio_txn.h"
#include "restart_gate.h"
#include "syslog_sink.h"
#include "usb_serial_host.h"
#include "wifi_eap.h"
#include "wifi_mgr.h"
#include "ws_bridge.h"

#ifdef CONFIG_DKS_ENABLE_WIRELESS
#include "prov_ble.h"
#endif

static const char *TAG = "console";

#define CONSOLE_UART        UART_NUM_0
#define CONSOLE_LINE_MAX    256U
#define CONSOLE_NDJSON_MAX  2048U
#define CONSOLE_RESP_BUF    1024U
#define CONSOLE_OUT_BUF     2048U
#define CONSOLE_PROMPT_MS   60000U

static char s_line_buf[CONSOLE_NDJSON_MAX + 1U];
static char s_resp_buf[CONSOLE_RESP_BUF];
static char s_out_buf[CONSOLE_OUT_BUF];
static char s_prompt_buf[128];

/* Peek + WDT-safe linenoise reader state (used only on console_task) */
static bool s_prev_cr = false;
static bool s_has_peek = false;
static uint8_t s_peek_ch = 0;
static bool s_probe_skip = false;
static int64_t s_dsr_deadline_us = 0;
static uint8_t s_replay_buf[20];
static size_t s_replay_len = 0;
static size_t s_replay_pos = 0;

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

/* Staged configuration state (committed atomically via "save", cancelled via "discard") */
static bool s_staged_dirty = false;
static bool s_staged_needs_restart = false;
static bridge_config_t s_staged_cfg;
#ifdef CONFIG_DKS_ENABLE_WIRELESS
static bool s_staged_eap_dirty = false;
static bool s_staged_eap_clear = false;
static wifi_eap_config_t s_staged_eap_cfg;
#endif

static bool console_has_staged_changes(void)
{
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    return s_staged_dirty || s_staged_eap_dirty;
#else
    return s_staged_dirty;
#endif
}

static void console_get_effective_cfg(bridge_config_t *out)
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

static void console_stage_begin(void)
{
    if (!s_staged_dirty) {
        config_store_get(&s_staged_cfg);
        s_staged_dirty = true;
    }
}

static const char *console_prompt(void)
{
    return console_has_staged_changes() ? "dks*> " : "dks> ";
}

static void write_str(const char *s)
{
    log_ring_write_console(s);
}

static void console_print_save_reminder(void)
{
    write_str("Reminder: unsaved changes — run \"save\" to commit (or \"discard\" to cancel).\r\n");
}

static void write_bytes_raw(const char *s, size_t len)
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

static bool read_prompt_line(char *buf, size_t buf_size, uint32_t timeout_ms, bool echo_input, bool mask_input)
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

static void console_reset_settings_hook(void)
{
    (void)config_store_reset();
    ws_bridge_zeroize_claim_code();
    ws_bridge_clear_rtc_backoff();
    radio_txn_clear_rtc();
}

static void console_factory_reset_hook(void)
{
    (void)config_store_reset();
    (void)device_identity_wipe_for_factory_key_reset();
    ws_bridge_zeroize_claim_code();
    ws_bridge_clear_rtc_backoff();
    radio_txn_clear_rtc();
}

/* ---------------- Shared helpers & mutators ---------------- */

static void print_cfg_update_err(esp_err_t err, const char *err_code, const char *err_msg)
{
    if (err == ESP_ERR_INVALID_STATE) {
        write_str("error: busy: A server/network trial is in progress; try again when it ends.\r\n");
    } else {
        snprintf(s_out_buf, sizeof(s_out_buf), "error: %s: %s\r\n", err_code, err_msg);
        write_str(s_out_buf);
    }
}

static void print_restart_refusal(dks_restart_action_t act)
{
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN) {
        write_str("error: session_open: A board session is open; try again when it ends.\r\n");
    } else if (dks_restart_gate_is_pending()) {
        write_str("error: restart_pending: A restart is already scheduled; wait for it to finish.\r\n");
    } else {
        write_str("error: busy: A radio command is running; try again in a few seconds.\r\n");
    }
}

static bool stage_config_mutation(config_store_mutator_t mut,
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

static void format_utc_time(int64_t epoch_s, char *buf, size_t cap)
{
    time_t t = (time_t)epoch_s;
    struct tm tm_utc;
    if (gmtime_r(&t, &tm_utc) != NULL &&
        strftime(buf, cap, "%Y-%m-%d %H:%M:%S UTC", &tm_utc) > 0) {
        return;
    }
    strlcpy(buf, "unknown", cap);
}

static void format_local_time(int64_t epoch_s, char *buf, size_t cap)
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

static bool has_help_flag(int argc, char **argv)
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

static void print_unknown_subcmd(const char *cmd,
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
static int print_help_for(const char *cmd);
static const char *suggest_closest_cmd(const char *input);

static void print_net_usage(void)
{
    write_str(
        "net - Ethernet, DNS, mDNS, syslog, watchdog, and diagnostics\r\n\r\n"
        "USAGE\r\n"
        "  net\r\n"
        "  net dhcp\r\n"
        "  net static <ip> <mask> [gw] [dns]\r\n"
        "  net hostname [name]\r\n"
        "  net mdns [enable|disable|hostname [name]]\r\n"
        "  net dns [status|set <primary> [backup]|dhcp]\r\n"
        "  net info\r\n"
        "  net ping <host> [count]\r\n"
        "  net lookup <host>\r\n"
        "  net test\r\n"
        "  net eth [status|auto|100full|100half|10full|10half]\r\n"
        "  net syslog [status|set <host> [port]|enable|disable]\r\n"
        "  net watchdog [status|enable|disable|timeout <sec>|reset]\r\n\r\n"
        "EXAMPLES\r\n"
        "  net\r\n"
        "  net static 192.168.1.50 255.255.255.0 192.168.1.1\r\n"
        "  net ping 8.8.8.8 4\r\n"
        "  net test\r\n");
}

static void print_ntp_usage(void)
{
    write_str(
        "ntp - Configure SNTP time sync and timezone\r\n\r\n"
        "USAGE\r\n"
        "  ntp\r\n"
        "  ntp status\r\n"
        "  ntp server [host]\r\n"
        "  ntp clear\r\n"
        "  ntp enable\r\n"
        "  ntp disable\r\n"
        "  ntp sync\r\n"
        "  ntp tz [tz]\r\n\r\n"
        "EXAMPLES\r\n"
        "  ntp\r\n"
        "  ntp tz America/Chicago\r\n"
        "  ntp server time.nist.gov\r\n"
        "  ntp sync\r\n");
}

static void print_rtc_usage(void)
{
    write_str(
        "rtc - View or set the system clock\r\n\r\n"
        "USAGE\r\n"
        "  rtc\r\n"
        "  rtc status\r\n"
        "  rtc set <YYYY-MM-DD> <HH:MM:SS>\r\n"
        "  rtc sync\r\n\r\n"
        "EXAMPLES\r\n"
        "  rtc\r\n"
        "  rtc set 2026-12-15 14:30:00\r\n"
        "  rtc sync\r\n");
}

static void print_server_usage(void)
{
    write_str(
        "server - View or configure the cloud WebSocket server URL\r\n\r\n"
        "USAGE\r\n"
        "  server\r\n"
        "  server set <wss://...>\r\n"
        "  server clear\r\n\r\n"
        "EXAMPLES\r\n"
        "  server\r\n"
        "  server set wss://gate.example.com/api/bridge/v1\r\n"
        "  server clear\r\n");
}

static void print_ota_usage(void)
{
    write_str(
        "ota - Check firmware status or install OTA updates\r\n\r\n"
        "USAGE\r\n"
        "  ota\r\n"
        "  ota status\r\n"
        "  ota watch\r\n"
        "  ota update <latest|version>\r\n\r\n"
        "EXAMPLES\r\n"
        "  ota\r\n"
        "  ota update latest\r\n"
        "  ota update 1.15.2\r\n");
}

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

#ifdef CONFIG_DKS_ENABLE_WIRELESS
static void print_wifi_usage(void)
{
    write_str(
        "wifi - Configure Wi-Fi and 802.1X EAP credentials\r\n\r\n"
        "USAGE\r\n"
        "  wifi\r\n"
        "  wifi setup\r\n"
        "  wifi off\r\n"
        "  wifi eap\r\n"
        "  wifi eap set <peap|ttls> <ssid> <user> [identity]\r\n"
        "  wifi eap clear\r\n\r\n"
        "EXAMPLES\r\n"
        "  wifi\r\n"
        "  wifi setup\r\n"
        "  wifi eap set peap CorpNet alice\r\n"
        "  wifi off\r\n");
}

static void print_ble_usage(void)
{
    write_str(
        "ble - Control offline BLE provisioning\r\n\r\n"
        "USAGE\r\n"
        "  ble\r\n"
        "  ble status\r\n"
        "  ble start\r\n"
        "  ble stop\r\n\r\n"
        "EXAMPLES\r\n"
        "  ble\r\n"
        "  ble start\r\n"
        "  ble stop\r\n");
}
#endif

static void print_status_usage(void)
{
    write_str(
        "status - Show system, network, serial, and radio summary\r\n\r\n"
        "USAGE\r\n"
        "  status\r\n\r\n"
        "EXAMPLES\r\n"
        "  status\r\n"
        "  net info\r\n");
}

static void print_uptime_usage(void)
{
    write_str(
        "uptime - Show uptime, local/UTC time, reset reason, and free memory\r\n\r\n"
        "USAGE\r\n"
        "  uptime\r\n\r\n"
        "EXAMPLES\r\n"
        "  uptime\r\n"
        "  rtc\r\n");
}

static void print_id_usage(void)
{
    write_str(
        "id - Show bridge ID, variant, key source, and claim code\r\n\r\n"
        "USAGE\r\n"
        "  id\r\n\r\n"
        "EXAMPLES\r\n"
        "  id\r\n"
        "  claim-code\r\n");
}

static void print_diag_usage(void)
{
    write_str(
        "diag - Show heap, task stacks, security, and crash diagnostics\r\n\r\n"
        "USAGE\r\n"
        "  diag\r\n\r\n"
        "EXAMPLES\r\n"
        "  diag\r\n"
        "  tasks\r\n"
        "  heap\r\n");
}

static void print_tasks_usage(void)
{
    write_str(
        "tasks - Show FreeRTOS task states, priorities, and stack high-water marks\r\n\r\n"
        "USAGE\r\n"
        "  tasks\r\n\r\n"
        "EXAMPLES\r\n"
        "  tasks\r\n"
        "  diag\r\n");
}

static void print_heap_usage(void)
{
    write_str(
        "heap - Show capability-specific heap free, min-free, largest block, and fragmentation\r\n\r\n"
        "USAGE\r\n"
        "  heap\r\n\r\n"
        "EXAMPLES\r\n"
        "  heap\r\n"
        "  diag\r\n");
}

static void print_nvs_usage(void)
{
    write_str(
        "nvs - Inspect NVS keys and non-secret values (secrets always redacted)\r\n\r\n"
        "USAGE\r\n"
        "  nvs dump [namespace]\r\n"
        "  nvs get <namespace> <key>\r\n\r\n"
        "EXAMPLES\r\n"
        "  nvs dump\r\n"
        "  nvs dump bridge_cfg\r\n"
        "  nvs get bridge_cfg server_url\r\n");
}

static void print_loglevel_usage(void)
{
    write_str(
        "loglevel - Set runtime ESP_LOG verbosity for a tag or all tags (*)\r\n\r\n"
        "USAGE\r\n"
        "  loglevel <tag> <none|error|warn|info|debug|verbose>\r\n"
        "  loglevel <none|error|warn|info|debug|verbose>\r\n\r\n"
        "EXAMPLES\r\n"
        "  loglevel eh_host_feat_rpc error\r\n"
        "  loglevel ws_link debug\r\n"
        "  loglevel * warn\r\n");
}

static void print_claim_code_usage(void)
{
    write_str(
        "claim-code - Show RAM claim code for linking this bridge\r\n\r\n"
        "USAGE\r\n"
        "  claim-code\r\n\r\n"
        "EXAMPLES\r\n"
        "  claim-code\r\n"
        "  login\r\n");
}

static void print_logs_usage(void)
{
    write_str(
        "logs - Print buffered console and system log lines\r\n\r\n"
        "USAGE\r\n"
        "  logs\r\n\r\n"
        "EXAMPLES\r\n"
        "  logs\r\n"
        "  log on\r\n");
}

static void print_log_usage(void)
{
    write_str(
        "log - Enable or disable live log output on UART0\r\n\r\n"
        "USAGE\r\n"
        "  log <on|off>\r\n\r\n"
        "EXAMPLES\r\n"
        "  log on\r\n"
        "  log off\r\n");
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

static void print_restart_usage(void)
{
    write_str(
        "restart - Reboot the bridge (gated by active session/radio)\r\n\r\n"
        "USAGE\r\n"
        "  restart\r\n\r\n"
        "EXAMPLES\r\n"
        "  restart\r\n"
        "  status\r\n");
}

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

static void print_reset_settings_usage(void)
{
    write_str(
        "reset-settings - Wipe NVS settings while keeping device identity\r\n\r\n"
        "USAGE\r\n"
        "  reset-settings [-y|--yes]\r\n\r\n"
        "EXAMPLES\r\n"
        "  reset-settings\r\n"
        "  reset-settings -y\r\n");
}

static void print_factory_reset_usage(void)
{
    write_str(
        "factory-reset - Wipe all NVS data (preserves hardware eFuse key)\r\n\r\n"
        "USAGE\r\n"
        "  factory-reset [-y|--yes]\r\n\r\n"
        "EXAMPLES\r\n"
        "  factory-reset\r\n"
        "  factory-reset -y\r\n");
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

static struct {
    struct arg_end *end;
} s_id_args;

static int cmd_id_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("id");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_id_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_id_args.end, argv[0]);
        return 1;
    }

    bridge_config_t cfg;
    config_store_get(&cfg);

    const char *id = device_identity_get_id();
    char fmt_id[24];
    if (strlen(id) == DEVICE_ID_HEX_LEN) {
        snprintf(fmt_id, sizeof(fmt_id), "%.4s-%.4s-%.4s-%.4s", id, id + 4, id + 8, id + 12);
    } else {
        snprintf(fmt_id, sizeof(fmt_id), "%s", id);
    }

    char claim_line[48] = "Linked: yes";
    if (!cfg.linked) {
        char code[10];
        if (ws_bridge_get_claim_code(code)) {
            snprintf(claim_line, sizeof(claim_line), "Claim Code: %s", code);
        } else {
            snprintf(claim_line, sizeof(claim_line), "Claim Code: (unavailable)");
        }
    }

    snprintf(s_out_buf, sizeof(s_out_buf),
             "Bridge ID: %s (%s)\r\n"
             "Variant:   %s\r\n"
             "Key Src:   %s\r\n"
             "%s\r\n",
             fmt_id, id,
             CONFIG_DKS_BOARD_VARIANT,
             device_identity_get_key_source(),
             claim_line);
    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return 0;
}

static struct {
    struct arg_end *end;
} s_claim_args;

static int cmd_claim_code_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("claim-code");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_claim_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_claim_args.end, argv[0]);
        return 1;
    }

    bridge_config_t cfg;
    config_store_get(&cfg);

    if (cfg.linked) {
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        write_str("Device is already linked.\r\n");
        return 0;
    }

    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    char code[10];
    if (!ws_bridge_get_claim_code(code)) {
        write_str("Claim Code: (unavailable)\r\n");
        return 0;
    }

    snprintf(s_out_buf, sizeof(s_out_buf), "Claim Code: %s\r\n", code);
    write_str(s_out_buf);
    return 0;
}

static struct {
    struct arg_end *end;
} s_status_args;

static int cmd_status_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("status");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_status_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_status_args.end, argv[0]);
        return 1;
    }

    bridge_config_t cfg;
    eth_status_t eth;
    ws_bridge_status_t ws;
    usb_host_status_t usb;
    diag_heap_info_t heap;
    diag_crash_summary_t crash;

    console_get_effective_cfg(&cfg);
    eth_mgr_get_status(&eth);
    ws_bridge_get_status(&ws);
    usb_serial_host_get_status(&usb);
    diag_heap(&heap);
    bool has_crash = diag_get_crash_summary(&crash, true);

    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    unsigned chip_major = (unsigned)(chip_info.revision / 100U);
    unsigned chip_minor = (unsigned)(chip_info.revision % 100U);
    uint64_t uptime_s = (uint64_t)(esp_timer_get_time() / 1000000ULL);

    const char *prof_ver = dks_at_profile_validate(dks_at_profile_default()) ? "verified" : "unverified";

    int pos = snprintf(
        s_out_buf, sizeof(s_out_buf),
        "Firmware:   %s (%s, chipRev=%u.%u)\r\n"
        "Key Source: %s (init=%s)\r\n"
        "Linked:     %s\r\n"
        "Uptime:     %" PRIu64 " s\r\n"
        "Reset:      %s\r\n"
        "Clock:      %s\r\n"
        "Ethernet:   %s (IP=%s, MAC=%s)\r\n",
        esp_app_get_description()->version,
        CONFIG_DKS_BOARD_VARIANT,
        chip_major, chip_minor,
        device_identity_get_key_source(),
        device_identity_get_init_reason_str(),
        cfg.linked ? "yes" : "no",
        uptime_s,
        diag_reset_reason(),
        clock_trust_is_sntp_synced() ? "sntp" : "floor",
        eth.link_up ? "up" : "down",
        eth.has_ip ? eth.ip_str : "-",
        eth.mac_str[0] ? eth.mac_str : "-");

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    wifi_status_t wifi;
    wifi_mgr_get_status(&wifi);
    if (pos > 0 && (size_t)pos < sizeof(s_out_buf)) {
        size_t rem = sizeof(s_out_buf) - (size_t)pos;
        int n = snprintf(s_out_buf + pos, rem,
                         "Wi-Fi:      %s (SSID=%s, IP=%s, RSSI=%d)\r\n",
                         wifi.connected ? "connected" : "disconnected",
                         wifi.sta_ssid[0] ? wifi.sta_ssid : "-",
                         wifi.ip_str[0] ? wifi.ip_str : "-",
                         (int)wifi.rssi);
        pos = (n < 0 || (size_t)n >= rem) ? (int)(sizeof(s_out_buf) - 1U) : (pos + n);
    }
#endif

    if (pos > 0 && (size_t)pos < sizeof(s_out_buf)) {
        size_t rem = sizeof(s_out_buf) - (size_t)pos;
        int n = snprintf(
            s_out_buf + pos, rem,
            "Server:     %s (stage=%s, state=%s)\r\n"
            "Serial:     %s (%" PRIu32 " 8N1, VID:PID=%04X:%04X)\r\n"
            "Radio:      %s (profile: %s, update_mode=%s)\r\n"
            "Heap:       internal free=%u B, min=%u B\r\n"
            "Log Drops:  %" PRIu32 "\r\n",
            cfg.server_url[0] ? cfg.server_url : "(not set)",
            ws_bridge_get_server_stage(),
            ws_bridge_get_server_state(),
            usb.connected ? "ready" : "disconnected",
            usb.baud_rate,
            (unsigned)usb.vid,
            (unsigned)usb.pid,
            radio_txn_get_state_str(),
            prof_ver,
            radio_txn_is_update_mode() ? "yes" : "no",
            (unsigned)heap.internal_free_bytes,
            (unsigned)heap.internal_min_free_bytes,
            log_ring_get_dropped_count());
        pos = (n < 0 || (size_t)n >= rem) ? (int)(sizeof(s_out_buf) - 1U) : (pos + n);
    }

    if (has_crash && crash.has_crash && pos > 0 && (size_t)pos < sizeof(s_out_buf)) {
        snprintf(s_out_buf + pos, sizeof(s_out_buf) - (size_t)pos,
                 "Last Crash: task=%s pc=0x%08" PRIX32 " cause=0x%08" PRIX32 " elf=%s\r\n",
                 crash.exc_task, crash.exc_pc, crash.ex_cause, crash.app_elf_sha256);
    }

    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return 0;
}

static struct {
    struct arg_end *end;
} s_diag_args;

static int cmd_diag_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("diag");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_diag_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_diag_args.end, argv[0]);
        return 1;
    }

    diag_heap_info_t heap;
    diag_security_t sec;
    diag_crash_summary_t crash;
    diag_task_hwm_t hwms[16];

    diag_heap(&heap);
    diag_security_summary(&sec);
    bool has_crash = diag_get_crash_summary(&crash, false);
    size_t hwm_cnt = diag_stack_report(hwms, 16);

    int pos = snprintf(
        s_out_buf, sizeof(s_out_buf),
        "Reset:      %s\r\n"
        "Security:   key=%s, flash_enc=%s, nvs_enc=%s\r\n"
        "Heap Int:   free=%u B, min=%u B\r\n"
        "Heap PSRAM: free=%u B, min=%u B\r\n"
        "Log Drops:  %" PRIu32 "\r\n",
        diag_reset_reason(),
        sec.key_source ? sec.key_source : "unknown",
        sec.flash_encryption_enabled ? "yes" : "no",
        sec.nvs_encrypted ? "yes" : "no",
        (unsigned)heap.internal_free_bytes,
        (unsigned)heap.internal_min_free_bytes,
        (unsigned)heap.spiram_free_bytes,
        (unsigned)heap.spiram_min_free_bytes,
        log_ring_get_dropped_count());

    if (has_crash && crash.has_crash && pos > 0 && (size_t)pos < sizeof(s_out_buf)) {
        size_t rem = sizeof(s_out_buf) - (size_t)pos;
        int n = snprintf(s_out_buf + pos, rem,
                         "Core Dump:  task=%s pc=0x%08" PRIX32 " cause=0x%08" PRIX32 " elf=%s\r\n",
                         crash.exc_task, crash.exc_pc, crash.ex_cause, crash.app_elf_sha256);
        pos = (n < 0 || (size_t)n >= rem) ? (int)(sizeof(s_out_buf) - 1U) : (pos + n);
    }

    if (hwm_cnt > 0 && pos > 0 && (size_t)pos < sizeof(s_out_buf)) {
        size_t rem = sizeof(s_out_buf) - (size_t)pos;
        int n = snprintf(s_out_buf + pos, rem, "Task Stacks (min free B):\r\n");
        pos = (n < 0 || (size_t)n >= rem) ? (int)(sizeof(s_out_buf) - 1U) : (pos + n);
        for (size_t i = 0; i < hwm_cnt && (size_t)pos < sizeof(s_out_buf); i++) {
            rem = sizeof(s_out_buf) - (size_t)pos;
            n = snprintf(s_out_buf + pos, rem, "  %-16s %" PRIu32 "\r\n",
                         hwms[i].name, hwms[i].high_water_mark_bytes);
            pos = (n < 0 || (size_t)n >= rem) ? (int)(sizeof(s_out_buf) - 1U) : (pos + n);
        }
    }

    write_str(s_out_buf);
    return 0;
}

static struct {
    struct arg_end *end;
} s_logs_args;

static int cmd_logs_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("logs");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_logs_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_logs_args.end, argv[0]);
        return 1;
    }

    uint32_t next = 0;
    bool lost = false;
    size_t n = log_ring_read_since(0, s_out_buf, sizeof(s_out_buf) - 1U, &next, &lost);
    if (lost) {
        write_str("(older log lines overwritten)\r\n");
    }
    if (n == 0U) {
        write_str("(no buffered logs)\r\n");
        return 0;
    }
    s_out_buf[n] = '\0';
    write_str(s_out_buf);
    if (s_out_buf[n - 1U] != '\n') {
        write_str("\r\n");
    }
    return 0;
}

static struct {
    struct arg_str *mode;
    struct arg_end *end;
} s_log_args;

static int cmd_log_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("log");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_log_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_log_args.end, argv[0]);
        return 1;
    }
    const char *m = s_log_args.mode->sval[0];
    if (strcasecmp(m, "on") == 0) {
        log_ring_set_uart_enabled(true);
        write_str("UART log output enabled.\r\n");
        return 0;
    }
    if (strcasecmp(m, "off") == 0) {
        log_ring_set_uart_enabled(false);
        write_str("UART log output disabled.\r\n");
        return 0;
    }
    write_str("error: invalid_args: usage: log on|off\r\n");
    return 1;
}

static struct {
    struct arg_end *end;
} s_tasks_args;

#ifdef CONFIG_FREERTOS_USE_TRACE_FACILITY
static const char *task_state_str(eTaskState st)
{
    switch (st) {
    case eRunning:
        return "Run";
    case eReady:
        return "Rdy";
    case eBlocked:
        return "Blk";
    case eSuspended:
        return "Sus";
    case eDeleted:
        return "Del";
    default:
        return "?";
    }
}
#endif

static int cmd_tasks_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("tasks");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_tasks_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_tasks_args.end, argv[0]);
        return 1;
    }

#ifdef CONFIG_FREERTOS_USE_TRACE_FACILITY
    UBaseType_t n = uxTaskGetNumberOfTasks();
    size_t cap = (size_t)n + 4U;
    TaskStatus_t *arr = (TaskStatus_t *)heap_caps_malloc(
        cap * sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!arr) {
        arr = (TaskStatus_t *)malloc(cap * sizeof(TaskStatus_t));
    }
    if (!arr) {
        write_str("error: no_mem: unable to allocate task snapshot\r\n");
        return 1;
    }
    UBaseType_t got = uxTaskGetSystemState(arr, (UBaseType_t)cap, NULL);
    for (UBaseType_t i = 1; i < got; i++) {
        TaskStatus_t key = arr[i];
        UBaseType_t j = i;
        while (j > 0 && arr[j - 1].uxCurrentPriority < key.uxCurrentPriority) {
            arr[j] = arr[j - 1];
            j--;
        }
        arr[j] = key;
    }

#if (configTASKLIST_INCLUDE_COREID == 1)
    write_str("Name             State  Prio  Core  StackFree(B)\r\n");
    write_str("---------------  -----  ----  ----  ------------\r\n");
    for (UBaseType_t i = 0; i < got; i++) {
        char core_buf[8];
        if (arr[i].xCoreID == tskNO_AFFINITY) {
            snprintf(core_buf, sizeof(core_buf), "any");
        } else {
            snprintf(core_buf, sizeof(core_buf), "%d", (int)arr[i].xCoreID);
        }
        unsigned long stack_free_b = (unsigned long)arr[i].usStackHighWaterMark * sizeof(StackType_t);
        snprintf(s_out_buf, sizeof(s_out_buf), "%-15s  %-5s  %4u  %-4s  %lu\r\n",
                 arr[i].pcTaskName ? arr[i].pcTaskName : "?",
                 task_state_str(arr[i].eCurrentState),
                 (unsigned)arr[i].uxCurrentPriority,
                 core_buf,
                 stack_free_b);
        write_str(s_out_buf);
    }
#else
    write_str("Name             State  Prio  StackFree(B)\r\n");
    write_str("---------------  -----  ----  ------------\r\n");
    for (UBaseType_t i = 0; i < got; i++) {
        unsigned long stack_free_b = (unsigned long)arr[i].usStackHighWaterMark * sizeof(StackType_t);
        snprintf(s_out_buf, sizeof(s_out_buf), "%-15s  %-5s  %4u  %lu\r\n",
                 arr[i].pcTaskName ? arr[i].pcTaskName : "?",
                 task_state_str(arr[i].eCurrentState),
                 (unsigned)arr[i].uxCurrentPriority,
                 stack_free_b);
        write_str(s_out_buf);
    }
#endif
    free(arr);
    return 0;
#else
    diag_task_hwm_t hwms[16];
    size_t hwm_cnt = diag_stack_report(hwms, 16);
    write_str("Task Stacks (min free B, trace facility disabled):\r\n");
    for (size_t i = 0; i < hwm_cnt; i++) {
        snprintf(s_out_buf, sizeof(s_out_buf), "  %-16s %" PRIu32 "\r\n",
                 hwms[i].name, hwms[i].high_water_mark_bytes);
        write_str(s_out_buf);
    }
    return 0;
#endif
}

static struct {
    struct arg_end *end;
} s_heap_args;

static int cmd_heap_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("heap");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_heap_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_heap_args.end, argv[0]);
        return 1;
    }

    static const struct {
        const char *label;
        uint32_t caps;
    } k_regions[] = {
        { "Internal SRAM", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT },
        { "DMA SRAM",      MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL },
        { "PSRAM",         MALLOC_CAP_SPIRAM },
    };

    write_str("Region         Free(B)    MinFree(B)  Largest(B)  Frag%\r\n");
    write_str("-------------  ---------  ----------  ----------  -----\r\n");
    for (size_t i = 0; i < sizeof(k_regions) / sizeof(k_regions[0]); i++) {
        multi_heap_info_t info;
        heap_caps_get_info(&info, k_regions[i].caps);
        size_t free_b = info.total_free_bytes;
        size_t min_b = info.minimum_free_bytes;
        size_t largest = info.largest_free_block;
        unsigned frag = (free_b > 0U && largest <= free_b)
            ? (unsigned)(100U - (unsigned)((uint64_t)largest * 100ULL / (uint64_t)free_b))
            : 0U;
        snprintf(s_out_buf, sizeof(s_out_buf), "%-13s  %9u  %10u  %10u  %4u%%\r\n",
                 k_regions[i].label,
                 (unsigned)free_b,
                 (unsigned)min_b,
                 (unsigned)largest,
                 frag);
        write_str(s_out_buf);
    }
    return 0;
}

static struct {
    struct arg_str *sub;
    struct arg_str *a1;
    struct arg_str *a2;
    struct arg_end *end;
} s_nvs_args;

static bool contains_ci(const char *haystack, const char *needle)
{
    if (!haystack || !needle || !needle[0]) {
        return false;
    }
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p != '\0'; p++) {
        if (strncasecmp(p, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

static bool is_secret_nvs_key(const char *ns, const char *key)
{
    if (!key) {
        return true;
    }
    if (ns != NULL) {
        if (strcasecmp(ns, "nvs_keys") == 0) {
            return true;
        }
        if (strcasecmp(ns, "bridge_id") == 0 && contains_ci(key, "priv")) {
            return true;
        }
        if (strcasecmp(ns, "bridge_eap") == 0 &&
            (contains_ci(key, "pass") || contains_ci(key, "key") || contains_ci(key, "cert"))) {
            return true;
        }
    }
    static const char *const k_secret_substrings[] = {
        "pass", "priv", "secret", "key", "ver", "salt", "tok", "lu_user", "prev_net", "claim"
    };
    for (size_t i = 0; i < sizeof(k_secret_substrings) / sizeof(k_secret_substrings[0]); i++) {
        if (contains_ci(key, k_secret_substrings[i])) {
            return true;
        }
    }
    return false;
}

static const char *nvs_type_name(nvs_type_t type)
{
    switch (type) {
    case NVS_TYPE_U8:     return "u8";
    case NVS_TYPE_I8:     return "i8";
    case NVS_TYPE_U16:    return "u16";
    case NVS_TYPE_I16:    return "i16";
    case NVS_TYPE_U32:    return "u32";
    case NVS_TYPE_I32:    return "i32";
    case NVS_TYPE_U64:    return "u64";
    case NVS_TYPE_I64:    return "i64";
    case NVS_TYPE_STR:    return "str";
    case NVS_TYPE_BLOB:   return "blob";
    case NVS_TYPE_FLOAT:  return "float";
    case NVS_TYPE_DOUBLE: return "double";
    default:              return "?";
    }
}

static void print_nvs_entry_value(const char *ns, const char *key, nvs_type_t type)
{
    if (is_secret_nvs_key(ns, key)) {
        snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (%s) = <redacted>\r\n",
                 ns, key, nvs_type_name(type));
        write_str(s_out_buf);
        return;
    }

    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(ns, NVS_READONLY, &h);
    if (err != ESP_OK) {
        snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (%s) = <open err: %s>\r\n",
                 ns, key, nvs_type_name(type), esp_err_to_name(err));
        write_str(s_out_buf);
        return;
    }

    switch (type) {
    case NVS_TYPE_U8: {
        uint8_t v = 0;
        err = nvs_get_u8(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (u8) = %u\r\n", ns, key, (unsigned)v);
        }
        break;
    }
    case NVS_TYPE_I8: {
        int8_t v = 0;
        err = nvs_get_i8(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (i8) = %d\r\n", ns, key, (int)v);
        }
        break;
    }
    case NVS_TYPE_U16: {
        uint16_t v = 0;
        err = nvs_get_u16(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (u16) = %u\r\n", ns, key, (unsigned)v);
        }
        break;
    }
    case NVS_TYPE_I16: {
        int16_t v = 0;
        err = nvs_get_i16(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (i16) = %d\r\n", ns, key, (int)v);
        }
        break;
    }
    case NVS_TYPE_U32: {
        uint32_t v = 0;
        err = nvs_get_u32(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (u32) = %" PRIu32 "\r\n", ns, key, v);
        }
        break;
    }
    case NVS_TYPE_I32: {
        int32_t v = 0;
        err = nvs_get_i32(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (i32) = %" PRId32 "\r\n", ns, key, v);
        }
        break;
    }
    case NVS_TYPE_U64: {
        uint64_t v = 0;
        err = nvs_get_u64(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (u64) = %" PRIu64 "\r\n", ns, key, v);
        }
        break;
    }
    case NVS_TYPE_I64: {
        int64_t v = 0;
        err = nvs_get_i64(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (i64) = %" PRId64 "\r\n", ns, key, v);
        }
        break;
    }
    case NVS_TYPE_STR: {
        size_t len = 0;
        err = nvs_get_str(h, key, NULL, &len);
        if (err == ESP_OK) {
            char val[256];
            char safe[256];
            if (len <= sizeof(val)) {
                err = nvs_get_str(h, key, val, &len);
                if (err == ESP_OK) {
                    (void)dks_display_sanitize(val, safe, sizeof(safe));
                    snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (str) = \"%s\"\r\n", ns, key, safe);
                }
            } else {
                snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (str) = <%u bytes>\r\n",
                         ns, key, (unsigned)(len - 1U));
            }
        }
        break;
    }
    case NVS_TYPE_BLOB: {
        size_t len = 0;
        err = nvs_get_blob(h, key, NULL, &len);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (blob) = <blob %u bytes>\r\n",
                     ns, key, (unsigned)len);
        }
        break;
    }
    default:
        snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (%s) = <unsupported>\r\n",
                 ns, key, nvs_type_name(type));
        err = ESP_OK;
        break;
    }
    nvs_close(h);

    if (err != ESP_OK) {
        snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (%s) = <err: %s>\r\n",
                 ns, key, nvs_type_name(type), esp_err_to_name(err));
    }
    write_str(s_out_buf);
}

static int cmd_nvs_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("nvs");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_nvs_args);
    if (nerrors != 0 || s_nvs_args.sub->count == 0) {
        print_nvs_usage();
        return (nerrors != 0) ? 1 : 0;
    }

    const char *sub = s_nvs_args.sub->sval[0];
    if (strcasecmp(sub, "dump") == 0) {
        if (s_nvs_args.a2->count > 0) {
            print_nvs_usage();
            return 1;
        }
        const char *ns_filter = (s_nvs_args.a1->count > 0) ? s_nvs_args.a1->sval[0] : NULL;
        nvs_iterator_t it = NULL;
        esp_err_t err = nvs_entry_find(NVS_DEFAULT_PART_NAME, ns_filter, NVS_TYPE_ANY, &it);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            write_str("(no NVS entries found)\r\n");
            return 0;
        }
        if (err != ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "error: %s\r\n", esp_err_to_name(err));
            write_str(s_out_buf);
            return 1;
        }
        size_t count = 0;
        while (err == ESP_OK) {
            nvs_entry_info_t info;
            if (nvs_entry_info(it, &info) == ESP_OK) {
                print_nvs_entry_value(info.namespace_name, info.key, info.type);
                count++;
            }
            err = nvs_entry_next(&it);
        }
        nvs_release_iterator(it);
        if (count == 0U) {
            write_str("(no NVS entries found)\r\n");
        }
        return 0;
    }

    if (strcasecmp(sub, "get") == 0) {
        if (s_nvs_args.a1->count == 0 || s_nvs_args.a2->count == 0) {
            print_nvs_usage();
            return 1;
        }
        const char *ns = s_nvs_args.a1->sval[0];
        const char *key = s_nvs_args.a2->sval[0];
        if (is_secret_nvs_key(ns, key)) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s = <redacted>\r\n", ns, key);
            write_str(s_out_buf);
            return 0;
        }
        nvs_iterator_t it = NULL;
        esp_err_t err = nvs_entry_find(NVS_DEFAULT_PART_NAME, ns, NVS_TYPE_ANY, &it);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            snprintf(s_out_buf, sizeof(s_out_buf), "error: not_found: %s.%s\r\n", ns, key);
            write_str(s_out_buf);
            return 1;
        }
        if (err != ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "error: %s\r\n", esp_err_to_name(err));
            write_str(s_out_buf);
            return 1;
        }
        bool found = false;
        nvs_entry_info_t matched = {0};
        while (err == ESP_OK) {
            nvs_entry_info_t info;
            if (nvs_entry_info(it, &info) == ESP_OK && strcmp(info.key, key) == 0) {
                matched = info;
                found = true;
                break;
            }
            err = nvs_entry_next(&it);
        }
        nvs_release_iterator(it);
        if (!found) {
            snprintf(s_out_buf, sizeof(s_out_buf), "error: not_found: %s.%s\r\n", ns, key);
            write_str(s_out_buf);
            return 1;
        }
        print_nvs_entry_value(matched.namespace_name, matched.key, matched.type);
        return 0;
    }

    static const char *const k_nvs_subs[] = { "dump", "get" };
    print_unknown_subcmd("nvs", sub, k_nvs_subs, sizeof(k_nvs_subs) / sizeof(k_nvs_subs[0]));
    return 1;
}

static struct {
    struct arg_str *a1;
    struct arg_str *a2;
    struct arg_end *end;
} s_loglevel_args;

static bool parse_log_level(const char *s, esp_log_level_t *out_lvl, const char **out_name)
{
    if (!s || !out_lvl || !out_name) {
        return false;
    }
    static const struct {
        const char *name;
        esp_log_level_t lvl;
    } k_levels[] = {
        { "none",    ESP_LOG_NONE },
        { "error",   ESP_LOG_ERROR },
        { "warn",    ESP_LOG_WARN },
        { "info",    ESP_LOG_INFO },
        { "debug",   ESP_LOG_DEBUG },
        { "verbose", ESP_LOG_VERBOSE },
    };
    for (size_t i = 0; i < sizeof(k_levels) / sizeof(k_levels[0]); i++) {
        if (strcasecmp(s, k_levels[i].name) == 0) {
            *out_lvl = k_levels[i].lvl;
            *out_name = k_levels[i].name;
            return true;
        }
    }
    return false;
}

static int cmd_loglevel_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("loglevel");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_loglevel_args);
    if (nerrors != 0) {
        print_loglevel_usage();
        return 1;
    }
    if (s_loglevel_args.a1->count == 0) {
        print_loglevel_usage();
        return 0;
    }

    const char *tag = "*";
    const char *lvl_str = NULL;
    if (s_loglevel_args.a2->count == 0) {
        lvl_str = s_loglevel_args.a1->sval[0];
    } else {
        tag = s_loglevel_args.a1->sval[0];
        lvl_str = s_loglevel_args.a2->sval[0];
    }

    esp_log_level_t lvl = ESP_LOG_INFO;
    const char *norm_name = NULL;
    if (!parse_log_level(lvl_str, &lvl, &norm_name)) {
        print_loglevel_usage();
        return 1;
    }

    esp_log_level_set(tag, lvl);
    snprintf(s_out_buf, sizeof(s_out_buf), "Log level for \"%s\" set to %s.\r\n", tag, norm_name);
    write_str(s_out_buf);
    return 0;
}

/* ---------------- net (incl. net dns) ---------------- */

typedef struct {
    const char *ip;
    const char *mask;
    const char *gw;
    const char *dns;
} net_static_ctx_t;

typedef struct {
    const char *primary;
    const char *backup;
} net_dns_ctx_t;

static esp_err_t mut_net_dhcp(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->eth_use_static = false;
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_static(bridge_config_t *cfg, void *ctx)
{
    const net_static_ctx_t *ns = (const net_static_ctx_t *)ctx;
    if (strlen(ns->ip) >= sizeof(cfg->eth_ip) ||
        strlen(ns->mask) >= sizeof(cfg->eth_netmask) ||
        (ns->gw && strlen(ns->gw) >= sizeof(cfg->eth_gateway)) ||
        (ns->dns && strlen(ns->dns) >= sizeof(cfg->eth_dns))) {
        return ESP_ERR_INVALID_SIZE;
    }
    cfg->eth_use_static = true;
    strlcpy(cfg->eth_ip, ns->ip, sizeof(cfg->eth_ip));
    strlcpy(cfg->eth_netmask, ns->mask, sizeof(cfg->eth_netmask));
    if (ns->gw) {
        strlcpy(cfg->eth_gateway, ns->gw, sizeof(cfg->eth_gateway));
    } else {
        cfg->eth_gateway[0] = '\0';
    }
    if (ns->dns) {
        strlcpy(cfg->eth_dns, ns->dns, sizeof(cfg->eth_dns));
    } else {
        cfg->eth_dns[0] = '\0';
    }
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_hostname(bridge_config_t *cfg, void *ctx)
{
    const char *name = (const char *)ctx;
    if (strlen(name) >= sizeof(cfg->hostname)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(cfg->hostname, name, sizeof(cfg->hostname));
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_mdns_hostname(bridge_config_t *cfg, void *ctx)
{
    const char *name = (const char *)ctx;
    if (strlen(name) >= sizeof(cfg->mdns_hostname)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (!dks_hostname_valid(name)) {
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(cfg->mdns_hostname, name, sizeof(cfg->mdns_hostname));
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_mdns_enable(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->mdns_enabled = true;
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_mdns_disable(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->mdns_enabled = false;
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_dns_set(bridge_config_t *cfg, void *ctx)
{
    const net_dns_ctx_t *dc = (const net_dns_ctx_t *)ctx;
    if (!dc || !dc->primary || !dks_ipv4_parse(dc->primary, NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (dc->backup && dc->backup[0] != '\0' && !dks_ipv4_parse(dc->backup, NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(cfg->dns_primary, dc->primary, sizeof(cfg->dns_primary));
    if (dc->backup && dc->backup[0] != '\0') {
        strlcpy(cfg->dns_backup, dc->backup, sizeof(cfg->dns_backup));
    } else {
        cfg->dns_backup[0] = '\0';
    }
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_dns_clear(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->dns_primary[0] = '\0';
    cfg->dns_backup[0] = '\0';
    return ESP_OK;
}

static void format_netif_dns(esp_netif_t *netif, esp_netif_dns_type_t type, char *out, size_t cap)
{
    strlcpy(out, "-", cap);
    if (!netif) {
        return;
    }
    esp_netif_dns_info_t info = {0};
    if (esp_netif_get_dns_info(netif, type, &info) == ESP_OK &&
        info.ip.type == ESP_IPADDR_TYPE_V4 &&
        info.ip.u_addr.ip4.addr != 0U) {
        esp_ip4addr_ntoa(&info.ip.u_addr.ip4, out, (int)cap);
    }
}

static void cmd_net_dns_show(void)
{
    bridge_config_t cfg;
    console_get_effective_cfg(&cfg);

    char eth_d1[16], eth_d2[16];
    format_netif_dns(eth_mgr_get_netif(), ESP_NETIF_DNS_MAIN, eth_d1, sizeof(eth_d1));
    format_netif_dns(eth_mgr_get_netif(), ESP_NETIF_DNS_BACKUP, eth_d2, sizeof(eth_d2));

    int pos = snprintf(s_out_buf, sizeof(s_out_buf),
                       "DNS Mode:    %s\r\n"
                       "Configured:  primary=%s, backup=%s\r\n"
                       "ETH Active:  primary=%s, backup=%s\r\n",
                       cfg.dns_primary[0] ? "manual" : "dhcp",
                       cfg.dns_primary[0] ? cfg.dns_primary : "-",
                       cfg.dns_backup[0] ? cfg.dns_backup : "-",
                       eth_d1, eth_d2);

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    esp_netif_t *wn = wifi_mgr_get_netif();
    if (wn && pos > 0 && (size_t)pos < sizeof(s_out_buf)) {
        char wifi_d1[16], wifi_d2[16];
        format_netif_dns(wn, ESP_NETIF_DNS_MAIN, wifi_d1, sizeof(wifi_d1));
        format_netif_dns(wn, ESP_NETIF_DNS_BACKUP, wifi_d2, sizeof(wifi_d2));
        snprintf(s_out_buf + pos, sizeof(s_out_buf) - (size_t)pos,
                 "WiFi Active: primary=%s, backup=%s\r\n",
                 wifi_d1, wifi_d2);
    }
#else
    (void)pos;
#endif

    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

/* ---------------- net diagnostics / eth / syslog / watchdog ---------------- */

static void net_diag_line_cb(const char *line, void *ctx)
{
    (void)ctx;
    write_str(line);
    write_str("\r\n");
}

static esp_err_t mut_eth_phy(bridge_config_t *cfg, void *ctx)
{
    cfg->eth_phy_mode = *(const uint8_t *)ctx;
    return ESP_OK;
}

static const char *const k_eth_phy_names[] = { "auto", "100full", "100half", "10full", "10half" };

static void cmd_net_eth_status(void)
{
    bridge_config_t cfg;
    eth_status_t eth;
    console_get_effective_cfg(&cfg);
    eth_mgr_get_status(&eth);
    uint8_t mode = (cfg.eth_phy_mode <= 4U) ? cfg.eth_phy_mode : 0U;
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Configured PHY mode: %s\r\n"
             "Link:                %s (%u Mbps %s duplex)\r\n",
             k_eth_phy_names[mode],
             eth.link_up ? "up" : "down",
             (unsigned)eth.speed_mbps,
             eth.full_duplex ? "full" : "half");
    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

static int cmd_net_eth(const char *arg)
{
    if (arg == NULL || strcasecmp(arg, "status") == 0) {
        cmd_net_eth_status();
        return 0;
    }
    uint8_t mode = 0xFFU;
    for (uint8_t i = 0; i < (uint8_t)(sizeof(k_eth_phy_names) / sizeof(k_eth_phy_names[0])); i++) {
        if (strcasecmp(arg, k_eth_phy_names[i]) == 0) {
            mode = i;
            break;
        }
    }
    if (mode == 0xFFU) {
        print_net_usage();
        return 1;
    }
    if (!stage_config_mutation(mut_eth_phy, &mode, false,
                               "config_save_failed", "Failed to stage Ethernet PHY mode.")) {
        return 1;
    }
    write_str("Applying PHY mode (link will restart)...\r\n");
    esp_err_t err = eth_mgr_set_phy_mode(mode);
    if (err != ESP_OK) {
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "error: phy_apply_failed: %s (staged; applies on next boot after save)\r\n",
                 esp_err_to_name(err));
        write_str(s_out_buf);
        console_print_save_reminder();
        return 1;
    }
    snprintf(s_out_buf, sizeof(s_out_buf), "Ethernet PHY mode: %s (staged)\r\n", k_eth_phy_names[mode]);
    write_str(s_out_buf);
    console_print_save_reminder();
    return 0;
}

typedef struct {
    bool set_enabled;
    bool enabled;
    const char *host;
    uint16_t port;
} net_syslog_ctx_t;

static esp_err_t mut_net_syslog(bridge_config_t *cfg, void *ctx)
{
    const net_syslog_ctx_t *c = (const net_syslog_ctx_t *)ctx;
    if (c->host != NULL) {
        if (strlen(c->host) >= sizeof(cfg->syslog_host)) {
            return ESP_ERR_INVALID_SIZE;
        }
        strlcpy(cfg->syslog_host, c->host, sizeof(cfg->syslog_host));
        cfg->syslog_port = c->port;
    }
    if (c->set_enabled) {
        cfg->syslog_enabled = c->enabled;
    }
    return ESP_OK;
}

static void cmd_net_syslog_status(void)
{
    bridge_config_t cfg;
    syslog_sink_status_t st;
    console_get_effective_cfg(&cfg);
    syslog_sink_get_status(&st);
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Syslog:   %s\r\n"
             "Target:   %s:%u (UDP)\r\n"
             "Sent:     %" PRIu32 "\r\n"
             "Dropped:  %" PRIu32 "\r\n"
             "Errors:   %" PRIu32 "\r\n",
             cfg.syslog_enabled ? "enabled" : "disabled",
             cfg.syslog_host[0] ? cfg.syslog_host : "(none)",
             (unsigned)cfg.syslog_port,
             st.sent, st.dropped, st.errors);
    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

static int net_syslog_apply(const net_syslog_ctx_t *ctx)
{
    if (!stage_config_mutation(mut_net_syslog, (void *)ctx, false,
                               "invalid_syslog", "Failed to stage syslog settings (host required to enable).")) {
        return 1;
    }
    bridge_config_t cfg;
    console_get_effective_cfg(&cfg);
    syslog_sink_configure(cfg.syslog_enabled, cfg.syslog_host, cfg.syslog_port, cfg.hostname);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    cmd_net_syslog_status();
    console_print_save_reminder();
    return 0;
}

static int cmd_net_syslog(const char *a1, const char *a2, const char *a3)
{
    if (a1 == NULL || (strcasecmp(a1, "status") == 0 && a2 == NULL)) {
        cmd_net_syslog_status();
        return 0;
    }
    if (strcasecmp(a1, "set") == 0) {
        if (a2 == NULL) {
            print_net_usage();
            return 1;
        }
        unsigned long port = 514UL;
        if (a3 != NULL) {
            char *end = NULL;
            port = strtoul(a3, &end, 10);
            if (end == a3 || *end != '\0' || port == 0UL || port > 65535UL) {
                write_str("error: invalid_args: port must be 1-65535\r\n");
                return 1;
            }
        }
        if (!dks_hostname_valid(a2) && !dks_ipv4_parse(a2, NULL)) {
            write_str("error: invalid_args: invalid syslog host\r\n");
            return 1;
        }
        net_syslog_ctx_t ctx = { .set_enabled = false, .enabled = false, .host = a2, .port = (uint16_t)port };
        return net_syslog_apply(&ctx);
    }
    if ((strcasecmp(a1, "enable") == 0 || strcasecmp(a1, "disable") == 0) && a2 == NULL) {
        net_syslog_ctx_t ctx = { .set_enabled = true, .enabled = (strcasecmp(a1, "enable") == 0),
                                 .host = NULL, .port = 0 };
        return net_syslog_apply(&ctx);
    }
    print_net_usage();
    return 1;
}

typedef struct {
    bool enabled;
    uint32_t timeout_s;
} net_wdt_ctx_t;

static esp_err_t mut_net_wdt(bridge_config_t *cfg, void *ctx)
{
    const net_wdt_ctx_t *c = (const net_wdt_ctx_t *)ctx;
    cfg->net_wdt_enabled = c->enabled;
    cfg->net_wdt_timeout_s = c->timeout_s;
    return ESP_OK;
}

static void cmd_net_wdt_status(void)
{
    net_watchdog_status_t st;
    net_watchdog_get_status(&st);
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Net watchdog: %s\r\n"
             "Timeout:      %" PRIu32 " s\r\n"
             "Unhealthy:    %s (%" PRIu32 " s)\r\n"
             "Auto-reboots: %u/%u%s\r\n",
             st.enabled ? "enabled" : "disabled",
             st.timeout_s,
             st.unhealthy ? "yes" : "no", st.unhealthy_s,
             (unsigned)st.reboots, (unsigned)st.max_reboots,
             st.tripped_capped ? " (capped; run 'net watchdog reset')" : "");
    write_str(s_out_buf);
}

static int net_wdt_apply(bool enabled, uint32_t timeout_s)
{
    net_wdt_ctx_t ctx = { .enabled = enabled, .timeout_s = timeout_s };
    if (!stage_config_mutation(mut_net_wdt, &ctx, false,
                               "config_save_failed", "Failed to stage network watchdog settings.")) {
        return 1;
    }
    net_watchdog_configure(enabled, timeout_s);
    cmd_net_wdt_status();
    console_print_save_reminder();
    return 0;
}

static int cmd_net_watchdog(const char *a1, const char *a2)
{
    if (a1 == NULL || (strcasecmp(a1, "status") == 0 && a2 == NULL)) {
        cmd_net_wdt_status();
        return 0;
    }
    bridge_config_t cfg;
    console_get_effective_cfg(&cfg);
    uint32_t cur_s = (cfg.net_wdt_timeout_s != 0U) ? cfg.net_wdt_timeout_s : NET_WDT_DEFAULT_TIMEOUT_S;
    bool cur_en = cfg.net_wdt_enabled;
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    if ((strcasecmp(a1, "enable") == 0 || strcasecmp(a1, "disable") == 0) && a2 == NULL) {
        return net_wdt_apply(strcasecmp(a1, "enable") == 0, cur_s);
    }
    if (strcasecmp(a1, "timeout") == 0) {
        char *end = NULL;
        unsigned long v = (a2 != NULL) ? strtoul(a2, &end, 10) : 0UL;
        if (a2 == NULL || end == a2 || *end != '\0' ||
            v < NET_WDT_MIN_TIMEOUT_S || v > NET_WDT_MAX_TIMEOUT_S) {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "error: invalid_args: usage: net watchdog timeout <%u-%u seconds>\r\n",
                     (unsigned)NET_WDT_MIN_TIMEOUT_S, (unsigned)NET_WDT_MAX_TIMEOUT_S);
            write_str(s_out_buf);
            return 1;
        }
        return net_wdt_apply(cur_en, (uint32_t)v);
    }
    if (strcasecmp(a1, "reset") == 0 && a2 == NULL) {
        net_watchdog_reset_counter();
        write_str("Network watchdog reboot counter and unhealthy timer cleared.\r\n");
        return 0;
    }
    print_net_usage();
    return 1;
}

static const char *net_test_cert_flag_str(int flags, char *buf, size_t cap)
{
    if (!buf || cap == 0U) {
        return "";
    }
    /* mbedTLS X509 verify flag bit values (stable across mbedTLS 2.x-4.x). */
    static const struct { int bit; const char *name; } k_flags[] = {
        { 0x01, "expired" }, { 0x02, "revoked" }, { 0x04, "hostname_mismatch" },
        { 0x08, "untrusted_issuer" }, { 0x10, "crl_not_trusted" }, { 0x20, "crl_expired" },
        { 0x200, "not_yet_valid" },
    };
    buf[0] = '\0';
    for (size_t i = 0; i < sizeof(k_flags) / sizeof(k_flags[0]); i++) {
        if ((flags & k_flags[i].bit) != 0) {
            size_t used = strlen(buf);
            if (used + 1U >= cap) {
                break;
            }
            snprintf(buf + used, cap - used, "%s%s", used ? "," : "", k_flags[i].name);
        }
    }
    if (buf[0] == '\0') {
        strlcpy(buf, "none", cap);
    }
    return buf;
}

static int cmd_net_test(void)
{
    bridge_config_t cfg;
    console_get_effective_cfg(&cfg);
    dks_wss_url_t url;
    bool valid_url = (cfg.server_url[0] != '\0' && dks_url_parse_wss(cfg.server_url, &url));
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    if (!valid_url) {
        write_str("error: no_server: configure a valid server first (server set wss://...)\r\n");
        return 1;
    }
    const uint16_t port = url.has_port ? url.port : 443U;

    /* 1) DNS */
    int64_t t0 = esp_timer_get_time();
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM };
    struct addrinfo *res = NULL;
    int gai = getaddrinfo(url.host, NULL, &hints, &res);
    uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000LL);
    if (gai != 0 || res == NULL) {
        snprintf(s_out_buf, sizeof(s_out_buf), "DNS  %s: FAIL (getaddrinfo error %d, %" PRIu32 " ms)\r\n",
                 url.host, gai, ms);
        write_str(s_out_buf);
        if (res != NULL) {
            freeaddrinfo(res);
        }
        return 1;
    }
    char ipstr[48] = "?";
    if (res->ai_family == AF_INET) {
        (void)inet_ntop(AF_INET, &((struct sockaddr_in *)res->ai_addr)->sin_addr, ipstr, sizeof(ipstr));
    } else if (res->ai_family == AF_INET6) {
        (void)inet_ntop(AF_INET6, &((struct sockaddr_in6 *)res->ai_addr)->sin6_addr, ipstr, sizeof(ipstr));
    }
    snprintf(s_out_buf, sizeof(s_out_buf), "DNS  %s -> %s: OK (%" PRIu32 " ms)\r\n", url.host, ipstr, ms);
    write_str(s_out_buf);

    /* 2) TCP connect (non-blocking + select, 5 s) */
    int rc = -1;
    int err_no = 0;
    t0 = esp_timer_get_time();
    int fd = socket(res->ai_family, SOCK_STREAM, 0);
    if (fd < 0) {
        err_no = errno;
    } else {
        if (res->ai_family == AF_INET) {
            ((struct sockaddr_in *)res->ai_addr)->sin_port = htons(port);
        } else {
            ((struct sockaddr_in6 *)res->ai_addr)->sin6_port = htons(port);
        }
        int fl = fcntl(fd, F_GETFL, 0);
        (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        rc = connect(fd, res->ai_addr, res->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            fd_set wset;
            FD_ZERO(&wset);
            FD_SET(fd, &wset);
            struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
            (void)esp_task_wdt_reset();
            int sel = select(fd + 1, NULL, &wset, NULL, &tv);
            if (sel <= 0) {
                err_no = (sel == 0) ? ETIMEDOUT : errno;
                rc = -1;
            } else {
                int so_err = 0;
                socklen_t sl = sizeof(so_err);
                (void)getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &sl);
                err_no = so_err;
                rc = (so_err == 0) ? 0 : -1;
            }
        } else if (rc != 0) {
            err_no = errno;
        }
        close(fd);
    }
    freeaddrinfo(res);
    ms = (uint32_t)((esp_timer_get_time() - t0) / 1000LL);
    if (rc != 0) {
        snprintf(s_out_buf, sizeof(s_out_buf), "TCP  %s:%u: FAIL (%s, errno %d, %" PRIu32 " ms)\r\n",
                 ipstr, (unsigned)port, strerror(err_no), err_no, ms);
        write_str(s_out_buf);
        return 1;
    }
    snprintf(s_out_buf, sizeof(s_out_buf), "TCP  %s:%u: OK (%" PRIu32 " ms)\r\n", ipstr, (unsigned)port, ms);
    write_str(s_out_buf);

    /* 3) TLS handshake with the bridge's pinned-time-aware cert verifier */
    esp_tls_cfg_t tls_cfg = {
        .crt_bundle_attach = dks_crt_bundle_attach,
        .timeout_ms = 8000,
    };
    esp_tls_t *tls = esp_tls_init();
    if (tls == NULL) {
        write_str("TLS  FAIL (out of memory)\r\n");
        return 1;
    }
    (void)esp_task_wdt_reset();
    t0 = esp_timer_get_time();
    int tr = esp_tls_conn_new_sync(url.host, (int)strlen(url.host), (int)port, &tls_cfg, tls);
    ms = (uint32_t)((esp_timer_get_time() - t0) / 1000LL);
    int rc_ret = 0;
    if (tr == 1) {
        snprintf(s_out_buf, sizeof(s_out_buf), "TLS  %s: OK handshake (%" PRIu32 " ms)\r\n", url.host, ms);
        write_str(s_out_buf);
    } else {
        int tls_code = 0;
        int tls_flags = 0;
        esp_err_t last = ESP_FAIL;
        esp_tls_error_handle_t eh = NULL;
        if (esp_tls_get_error_handle(tls, &eh) == ESP_OK && eh != NULL) {
            last = esp_tls_get_and_clear_last_error(eh, &tls_code, &tls_flags);
        }
        char flag_buf[96];
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "TLS  %s: FAIL (%s, tls_code=-0x%04X, cert_flags=0x%X [%s], %" PRIu32 " ms)\r\n",
                 url.host, esp_err_to_name(last),
                 (unsigned)(tls_code < 0 ? -tls_code : tls_code), (unsigned)tls_flags,
                 net_test_cert_flag_str(tls_flags, flag_buf, sizeof(flag_buf)), ms);
        write_str(s_out_buf);
        if ((tls_flags & 0x200) != 0 || (tls_flags & 0x01) != 0) {
            write_str("hint: certificate date check failed; verify 'rtc status' / 'ntp sync'.\r\n");
        }
        rc_ret = 1;
    }
    (void)esp_tls_conn_destroy(tls);
    return rc_ret;
}

static struct {
    struct arg_str *sub;
    struct arg_str *a1;
    struct arg_str *a2;
    struct arg_str *a3;
    struct arg_str *a4;
    struct arg_end *end;
} s_net_args;

static int cmd_net_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_net_usage();
        return 0;
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_net_args);
    if (nerrors != 0) {
        print_net_usage();
        return 1;
    }

    if (s_net_args.sub->count == 0) {
        (void)net_diag_print_info(net_diag_line_cb, NULL);
        return 0;
    }

    const char *sub = s_net_args.sub->sval[0];
    if (strcasecmp(sub, "dhcp") == 0) {
        if (s_net_args.a1->count > 0) {
            print_net_usage();
            return 1;
        }
        if (!stage_config_mutation(mut_net_dhcp, NULL, true, "config_save_failed",
                                   "Failed to stage DHCP configuration.")) {
            return 1;
        }
        write_str("Staged Ethernet mode: DHCP (restart required on save).\r\n");
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "static") == 0) {
        if (s_net_args.a1->count == 0 || s_net_args.a2->count == 0) {
            print_net_usage();
            return 1;
        }
        const char *ip = s_net_args.a1->sval[0];
        const char *mask = s_net_args.a2->sval[0];
        const char *gw = (s_net_args.a3->count > 0) ? s_net_args.a3->sval[0] : NULL;
        const char *dns = (s_net_args.a4->count > 0) ? s_net_args.a4->sval[0] : NULL;
        if (!dks_ipv4_parse(ip, NULL) || !dks_ipv4_parse(mask, NULL) ||
            (gw && !dks_ipv4_parse(gw, NULL)) || (dns && !dks_ipv4_parse(dns, NULL))) {
            write_str("error: invalid_args: invalid IPv4 address\r\n");
            return 1;
        }
        net_static_ctx_t ctx = { .ip = ip, .mask = mask, .gw = gw, .dns = dns };
        if (!stage_config_mutation(mut_net_static, &ctx, true, "invalid_config",
                                   "Invalid static IPv4 configuration.")) {
            return 1;
        }
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Staged static IPv4: %s/%s (restart required on save).\r\n", ip, mask);
        write_str(s_out_buf);
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "hostname") == 0) {
        if (s_net_args.a2->count > 0) {
            print_net_usage();
            return 1;
        }
        if (s_net_args.a1->count == 0) {
            bridge_config_t cfg;
            console_get_effective_cfg(&cfg);
            snprintf(s_out_buf, sizeof(s_out_buf), "hostname: %s\r\n", cfg.hostname);
            write_str(s_out_buf);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            return 0;
        }
        const char *name = s_net_args.a1->sval[0];
        if (!stage_config_mutation(mut_net_hostname, (void *)name, true,
                                   "invalid_hostname", "Invalid hostname.")) {
            return 1;
        }
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Staged hostname: %s (restart required on save).\r\n", name);
        write_str(s_out_buf);
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "mdns") == 0) {
        if (s_net_args.a1->count == 0) {
            bridge_config_t cfg;
            console_get_effective_cfg(&cfg);
            const char *eff = cfg.mdns_hostname[0] ? cfg.mdns_hostname : cfg.hostname;
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "mDNS: %s (%s%s)\r\n",
                     cfg.mdns_enabled ? "enabled" : "disabled",
                     eff,
                     cfg.mdns_hostname[0] ? "" : " (inherits net hostname)");
            write_str(s_out_buf);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            return 0;
        }
        if (s_net_args.a3->count > 0) {
            print_net_usage();
            return 1;
        }
        const char *m = s_net_args.a1->sval[0];
        if (strcasecmp(m, "enable") == 0 && s_net_args.a2->count == 0) {
            if (!stage_config_mutation(mut_net_mdns_enable, NULL, true, "config_save_failed",
                                       "Failed to stage mDNS configuration.")) {
                return 1;
            }
            write_str("Staged mDNS: enabled (restart required on save).\r\n");
            console_print_save_reminder();
            return 0;
        }
        if (strcasecmp(m, "disable") == 0 && s_net_args.a2->count == 0) {
            if (!stage_config_mutation(mut_net_mdns_disable, NULL, true, "config_save_failed",
                                       "Failed to stage mDNS configuration.")) {
                return 1;
            }
            write_str("Staged mDNS: disabled (restart required on save).\r\n");
            console_print_save_reminder();
            return 0;
        }
        if (strcasecmp(m, "hostname") == 0) {
            if (s_net_args.a2->count == 0) {
                bridge_config_t cfg;
                console_get_effective_cfg(&cfg);
                const char *eff = cfg.mdns_hostname[0] ? cfg.mdns_hostname : cfg.hostname;
                snprintf(s_out_buf, sizeof(s_out_buf),
                         "mDNS: %s (%s%s)\r\n",
                         cfg.mdns_enabled ? "enabled" : "disabled",
                         eff,
                         cfg.mdns_hostname[0] ? "" : " (inherits net hostname)");
                write_str(s_out_buf);
                mbedtls_platform_zeroize(&cfg, sizeof(cfg));
                return 0;
            }
            const char *mname = s_net_args.a2->sval[0];
            if (!stage_config_mutation(mut_net_mdns_hostname, (void *)mname, true,
                                       "invalid_hostname", "Invalid mDNS hostname.")) {
                return 1;
            }
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "Staged mDNS hostname: %s (restart required on save).\r\n", mname);
            write_str(s_out_buf);
            console_print_save_reminder();
            return 0;
        }
        print_net_usage();
        return 1;
    }

    if (strcasecmp(sub, "dns") == 0) {
        if (s_net_args.a1->count == 0 ||
            (strcasecmp(s_net_args.a1->sval[0], "status") == 0 && s_net_args.a2->count == 0)) {
            cmd_net_dns_show();
            return 0;
        }
        const char *dsub = s_net_args.a1->sval[0];
        if (strcasecmp(dsub, "set") == 0) {
            if (s_net_args.a2->count == 0 || s_net_args.a4->count > 0) {
                print_net_usage();
                return 1;
            }
            const char *p = s_net_args.a2->sval[0];
            const char *b = (s_net_args.a3->count > 0) ? s_net_args.a3->sval[0] : "";
            if (!dks_ipv4_parse(p, NULL) || (b[0] != '\0' && !dks_ipv4_parse(b, NULL))) {
                write_str("error: invalid_args: invalid DNS IPv4 address\r\n");
                return 1;
            }
            net_dns_ctx_t dctx = { .primary = p, .backup = b };
            if (!stage_config_mutation(mut_net_dns_set, &dctx, false,
                                       "invalid_dns", "Failed to stage DNS override.")) {
                return 1;
            }
            bridge_config_t cfg;
            console_get_effective_cfg(&cfg);
            eth_mgr_apply_dns(&cfg);
            wifi_mgr_apply_dns(&cfg);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "DNS override applied (staged): primary=%s%s%s\r\n",
                     p, b[0] ? ", backup=" : "", b);
            write_str(s_out_buf);
            console_print_save_reminder();
            return 0;
        }
        if (strcasecmp(dsub, "dhcp") == 0 || strcasecmp(dsub, "clear") == 0) {
            if (s_net_args.a2->count > 0) {
                print_net_usage();
                return 1;
            }
            if (!stage_config_mutation(mut_net_dns_clear, NULL, false,
                                       "config_save_failed", "Failed to stage DNS clear.")) {
                return 1;
            }
            bridge_config_t cfg;
            console_get_effective_cfg(&cfg);
            eth_mgr_apply_dns(&cfg);
            wifi_mgr_apply_dns(&cfg);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            write_str("DNS override cleared (staged).\r\n");
            console_print_save_reminder();
            return 0;
        }
        print_net_usage();
        return 1;
    }

    const char *a1 = (s_net_args.a1->count > 0) ? s_net_args.a1->sval[0] : NULL;
    const char *a2 = (s_net_args.a2->count > 0) ? s_net_args.a2->sval[0] : NULL;
    const char *a3 = (s_net_args.a3->count > 0) ? s_net_args.a3->sval[0] : NULL;

    if (strcasecmp(sub, "info") == 0 && a1 == NULL) {
        (void)net_diag_print_info(net_diag_line_cb, NULL);
        return 0;
    }
    if (strcasecmp(sub, "ping") == 0) {
        uint32_t count = 0;
        if (a1 == NULL || a3 != NULL) {
            print_net_usage();
            return 1;
        }
        if (a2 != NULL) {
            char *end = NULL;
            unsigned long v = strtoul(a2, &end, 10);
            if (end == a2 || *end != '\0' || v == 0UL || v > 20UL) {
                write_str("error: invalid_args: count must be 1-20\r\n");
                return 1;
            }
            count = (uint32_t)v;
        }
        esp_err_t err = net_diag_ping(a1, count, net_diag_line_cb, NULL);
        return (err == ESP_OK) ? 0 : 1;
    }
    if (strcasecmp(sub, "lookup") == 0) {
        if (a1 == NULL || a2 != NULL) {
            print_net_usage();
            return 1;
        }
        return (net_diag_lookup(a1, net_diag_line_cb, NULL) == ESP_OK) ? 0 : 1;
    }
    if (strcasecmp(sub, "test") == 0 && a1 == NULL) {
        return cmd_net_test();
    }
    if (strcasecmp(sub, "eth") == 0 && a2 == NULL) {
        return cmd_net_eth(a1);
    }
    if (strcasecmp(sub, "syslog") == 0) {
        return cmd_net_syslog(a1, a2, a3);
    }
    if (strcasecmp(sub, "watchdog") == 0) {
        return cmd_net_watchdog(a1, a2);
    }

    static const char *const k_net_subs[] = {
        "dhcp", "static", "hostname", "mdns", "dns", "info",
        "ping", "lookup", "test", "eth", "syslog", "watchdog",
    };
    print_unknown_subcmd("net", sub, k_net_subs, sizeof(k_net_subs) / sizeof(k_net_subs[0]));
    return 1;
}

/* ---------------- server ---------------- */

static esp_err_t mut_server_set(bridge_config_t *cfg, void *ctx)
{
    const char *url = (const char *)ctx;
    if (strlen(url) >= sizeof(cfg->server_url)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(cfg->server_url, url, sizeof(cfg->server_url));
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_server_clear(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    strlcpy(cfg->server_url, CONFIG_DKS_DEFAULT_SERVER_URL, sizeof(cfg->server_url));
    return ESP_OK;
}

static struct {
    struct arg_str *sub;
    struct arg_str *url;
    struct arg_end *end;
} s_server_args;

static int cmd_server_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_server_usage();
        return 0;
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_server_args);
    if (nerrors != 0) {
        print_server_usage();
        return 1;
    }

    if (s_server_args.sub->count == 0) {
        bridge_config_t cfg;
        console_get_effective_cfg(&cfg);
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Server URL: %s\r\nStage:      %s\r\nState:      %s\r\n",
                 cfg.server_url[0] ? cfg.server_url : "(not configured)",
                 ws_bridge_get_server_stage(),
                 ws_bridge_get_server_state());
        write_str(s_out_buf);
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        return 0;
    }

    const char *sub = s_server_args.sub->sval[0];
    if (strcasecmp(sub, "set") == 0) {
        if (s_server_args.url->count == 0) {
            print_server_usage();
            return 1;
        }
        const char *url = s_server_args.url->sval[0];
        if (!stage_config_mutation(mut_server_set, (void *)url, true,
                                   "invalid_server_url", "Invalid or disallowed server URL.")) {
            return 1;
        }
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Staged server URL: %s (restart required on save).\r\n", url);
        write_str(s_out_buf);
        console_print_save_reminder();
        return 0;
    }
    if (strcasecmp(sub, "clear") == 0) {
        if (s_server_args.url->count > 0) {
            print_server_usage();
            return 1;
        }
        if (!stage_config_mutation(mut_server_clear, NULL, true,
                                   "config_save_failed", "Failed to stage server URL clear.")) {
            return 1;
        }
        write_str("Staged server URL: cleared to default (restart required on save).\r\n");
        console_print_save_reminder();
        return 0;
    }

    static const char *const k_server_subs[] = { "set", "clear" };
    print_unknown_subcmd("server", sub, k_server_subs, sizeof(k_server_subs) / sizeof(k_server_subs[0]));
    return 1;
}

/* ---------------- ntp ---------------- */

static esp_err_t mut_ntp_server(bridge_config_t *cfg, void *ctx)
{
    const char *srv = (const char *)ctx;
    if (strlen(srv) >= sizeof(cfg->ntp_server)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(cfg->ntp_server, srv, sizeof(cfg->ntp_server));
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_ntp_enable(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->ntp_enabled = true;
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_ntp_disable(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->ntp_enabled = false;
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_ntp_tz(bridge_config_t *cfg, void *ctx)
{
    const char *posix_tz = (const char *)ctx;
    if (!posix_tz || strlen(posix_tz) >= sizeof(cfg->timezone)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(cfg->timezone, posix_tz, sizeof(cfg->timezone));
    cfg->configured = true;
    return ESP_OK;
}

static void cmd_ntp_status(void)
{
    bridge_config_t cfg;
    clock_trust_ntp_status_t st;
    console_get_effective_cfg(&cfg);
    clock_trust_get_ntp_status(&st);

    char utc_buf[36];
    char local_buf[48];
    format_utc_time(st.now_epoch, utc_buf, sizeof(utc_buf));
    format_local_time(st.now_epoch, local_buf, sizeof(local_buf));

    char sync_detail[64];
    if (st.synced) {
        int64_t up_s = esp_timer_get_time() / 1000000LL;
        int64_t ago_s = (up_s >= st.last_sync_uptime_s) ? (up_s - st.last_sync_uptime_s) : 0;
        snprintf(sync_detail, sizeof(sync_detail),
                 "yes (count=%" PRIu32 ", %" PRId64 "s ago)",
                 st.sync_count, ago_s);
    } else {
        snprintf(sync_detail, sizeof(sync_detail), "no (count=%" PRIu32 ")", st.sync_count);
    }

    snprintf(s_out_buf, sizeof(s_out_buf),
             "Enabled:    %s\r\n"
             "Synced:     %s\r\n"
             "Server:     %s\r\n"
             "Active[0]:  %s\r\n"
             "Active[1]:  %s\r\n"
             "Timezone:   %s\r\n"
             "Local Time: %s\r\n"
             "UTC Time:   %s (epoch=%" PRId64 ")\r\n"
             "Floor:      %" PRId64 "\r\n",
             st.enabled ? "yes" : "no",
             sync_detail,
             st.configured_server,
             st.active_servers[0][0] ? st.active_servers[0] : "(none)",
             st.active_servers[1][0] ? st.active_servers[1] : "(none)",
             cfg.timezone[0] ? cfg.timezone : "UTC0",
             local_buf,
             utc_buf,
             st.now_epoch,
             st.floor_epoch);
    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

static struct {
    struct arg_str *sub;
    struct arg_str *arg;
    struct arg_end *end;
} s_ntp_args;

static int cmd_ntp_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_ntp_usage();
        return 0;
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_ntp_args);
    if (nerrors != 0) {
        print_ntp_usage();
        return 1;
    }

    if (s_ntp_args.sub->count == 0) {
        cmd_ntp_status();
        return 0;
    }

    const char *sub = s_ntp_args.sub->sval[0];
    if (strcasecmp(sub, "status") == 0 && s_ntp_args.arg->count == 0) {
        cmd_ntp_status();
        return 0;
    }

    if (strcasecmp(sub, "server") == 0 || strcasecmp(sub, "set") == 0) {
        if (s_ntp_args.arg->count == 0) {
            bridge_config_t cfg;
            console_get_effective_cfg(&cfg);
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "NTP Server: %s\r\n",
                     cfg.ntp_server[0] ? cfg.ntp_server : "pool.ntp.org (default)");
            write_str(s_out_buf);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            return 0;
        }
        const char *host = (strcasecmp(s_ntp_args.arg->sval[0], "default") == 0)
            ? ""
            : s_ntp_args.arg->sval[0];
        if (!stage_config_mutation(mut_ntp_server, (void *)host, false,
                                   "invalid_ntp_server",
                                   "Invalid NTP server (must be hostname/IPv4, max 64 chars).")) {
            return 1;
        }
        bridge_config_t cfg;
        console_get_effective_cfg(&cfg);
        clock_trust_reconfigure_sntp(cfg.ntp_enabled, cfg.ntp_server);
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "NTP server set to %s (staged).\r\n",
                 cfg.ntp_server[0] ? cfg.ntp_server : "pool.ntp.org");
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        write_str(s_out_buf);
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "clear") == 0 && s_ntp_args.arg->count == 0) {
        if (!stage_config_mutation(mut_ntp_server, (void *)"", false,
                                   "invalid_ntp_server", "Failed to clear NTP server.")) {
            return 1;
        }
        bridge_config_t cfg;
        console_get_effective_cfg(&cfg);
        clock_trust_reconfigure_sntp(cfg.ntp_enabled, cfg.ntp_server);
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        write_str("NTP server set to pool.ntp.org (staged).\r\n");
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "enable") == 0 && s_ntp_args.arg->count == 0) {
        if (!stage_config_mutation(mut_ntp_enable, NULL, false,
                                   "config_save_failed", "Failed to stage NTP enable.")) {
            return 1;
        }
        bridge_config_t cfg;
        console_get_effective_cfg(&cfg);
        clock_trust_reconfigure_sntp(true, cfg.ntp_server);
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        write_str("NTP enabled (staged).\r\n");
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "disable") == 0 && s_ntp_args.arg->count == 0) {
        if (!stage_config_mutation(mut_ntp_disable, NULL, false,
                                   "config_save_failed", "Failed to stage NTP disable.")) {
            return 1;
        }
        bridge_config_t cfg;
        console_get_effective_cfg(&cfg);
        clock_trust_reconfigure_sntp(false, cfg.ntp_server);
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        write_str("NTP disabled (staged).\r\n");
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "sync") == 0 && s_ntp_args.arg->count == 0) {
        write_str("Syncing NTP (up to 5 s)...\r\n");
        esp_err_t err = clock_trust_sync_now(5000U);
        if (err == ESP_ERR_INVALID_STATE) {
            write_str("error: ntp_disabled: NTP is disabled (run 'ntp enable').\r\n");
            return 1;
        }
        if (err == ESP_OK) {
            char utc_buf[36];
            format_utc_time((int64_t)time(NULL), utc_buf, sizeof(utc_buf));
            snprintf(s_out_buf, sizeof(s_out_buf), "Synced: %s\r\n", utc_buf);
            write_str(s_out_buf);
        } else {
            write_str("NTP sync timed out (network may be offline or server unreachable).\r\n");
        }
        return 0;
    }

    if (strcasecmp(sub, "tz") == 0) {
        if (s_ntp_args.arg->count == 0) {
            bridge_config_t cfg;
            console_get_effective_cfg(&cfg);
            int64_t now = (int64_t)time(NULL);
            char local_buf[48];
            char utc_buf[36];
            format_local_time(now, local_buf, sizeof(local_buf));
            format_utc_time(now, utc_buf, sizeof(utc_buf));
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "Timezone:   %s\r\nLocal Time: %s\r\nUTC Time:   %s\r\n",
                     cfg.timezone[0] ? cfg.timezone : "UTC0",
                     local_buf,
                     utc_buf);
            write_str(s_out_buf);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            return 0;
        }
        char posix_tz[65];
        if (!clock_trust_resolve_tz(s_ntp_args.arg->sval[0], posix_tz, sizeof(posix_tz))) {
            write_str("error: invalid_tz: Unknown timezone or invalid POSIX TZ string.\r\n");
            return 1;
        }
        if (!stage_config_mutation(mut_ntp_tz, posix_tz, false,
                                   "invalid_tz", "Failed to stage timezone.")) {
            return 1;
        }
        clock_trust_apply_tz(posix_tz);
        char local_buf[48];
        format_local_time((int64_t)time(NULL), local_buf, sizeof(local_buf));
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Timezone set to %s (local: %s, staged).\r\n",
                 posix_tz, local_buf);
        write_str(s_out_buf);
        console_print_save_reminder();
        return 0;
    }

    static const char *const k_ntp_subs[] = {
        "status", "server", "set", "clear", "enable", "disable", "sync", "tz",
    };
    print_unknown_subcmd("ntp", sub, k_ntp_subs, sizeof(k_ntp_subs) / sizeof(k_ntp_subs[0]));
    return 1;
}

/* ---------------- wifi & ble (CONFIG_DKS_ENABLE_WIRELESS only) ---------------- */

#ifdef CONFIG_DKS_ENABLE_WIRELESS
static esp_err_t mut_wifi_off(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->wifi_ssid[0] = '\0';
    cfg->wifi_pass[0] = '\0';
    return ESP_OK;
}

typedef struct {
    const char *ssid;
    const char *pass;
} wifi_save_ctx_t;

static esp_err_t mut_wifi_save(bridge_config_t *cfg, void *ctx)
{
    const wifi_save_ctx_t *w = (const wifi_save_ctx_t *)ctx;
    if (strlen(w->ssid) >= sizeof(cfg->wifi_ssid) || strlen(w->pass) >= sizeof(cfg->wifi_pass)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(cfg->wifi_ssid, w->ssid, sizeof(cfg->wifi_ssid));
    strlcpy(cfg->wifi_pass, w->pass, sizeof(cfg->wifi_pass));
    cfg->configured = true;
    return ESP_OK;
}

static void cmd_wifi_show(void)
{
    bridge_config_t cfg;
    wifi_status_t wifi;
    console_get_effective_cfg(&cfg);
    wifi_mgr_get_status(&wifi);

    snprintf(s_out_buf, sizeof(s_out_buf),
             "Wi-Fi Mode:       %d\r\n"
             "Connected:        %s\r\n"
             "Configured SSID:  %s\r\n"
             "Active IP:        %s\r\n"
             "RSSI:             %d dBm\r\n",
             (int)wifi.mode,
             wifi.connected ? "yes" : "no",
             cfg.wifi_ssid[0] ? cfg.wifi_ssid : "(none)",
             wifi.ip_str[0] ? wifi.ip_str : "-",
             (int)wifi.rssi);
    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

static bool is_valid_wifi_pass(const char *pass)
{
    if (!pass) {
        return false;
    }
    size_t len = strlen(pass);
    if (len == 0U) {
        return true;
    }
    if (len >= 8U && len <= 63U) {
        return true;
    }
    if (len == 64U) {
        for (size_t i = 0; i < 64U; i++) {
            if (!isxdigit((unsigned char)pass[i])) {
                return false;
            }
        }
        return true;
    }
    return false;
}

static void cmd_setup_wifi(void)
{
    (void)log_ring_set_dialog_active(true);

    static char chosen_ssid[33];
    static char chosen_pass[65];
    chosen_ssid[0] = '\0';
    chosen_pass[0] = '\0';

    {
        wifi_status_t cur_wifi;
        wifi_mgr_get_status(&cur_wifi);
        eth_status_t cur_eth;
        eth_mgr_get_status(&cur_eth);
        if (cur_wifi.connected && !cur_eth.has_ip && ws_bridge_is_session_active()) {
            write_str("A board session is open over Wi-Fi; scanning/joining will drop it.\r\n"
                      "Continue? [y/N]: ");
            if (!read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, true, false) ||
                (s_prompt_buf[0] != 'y' && s_prompt_buf[0] != 'Y')) {
                write_str("Cancelled.\r\n");
                goto done;
            }
        }
    }

    write_str("Scanning Wi-Fi networks (2.4/5 GHz)...\r\n");
    static wifi_ap_record_t records[20];
    uint16_t found = 0;
    esp_err_t err = wifi_mgr_scan(records, 20, &found);
    if (err != ESP_OK) {
        snprintf(s_out_buf, sizeof(s_out_buf), "Scan failed: %s\r\n", esp_err_to_name(err));
        write_str(s_out_buf);
    } else if (found == 0) {
        write_str("No networks found.\r\n");
    } else {
        for (uint16_t i = 0; i < found; i++) {
            char list_ssid[33];
            (void)dks_display_sanitize((const char *)records[i].ssid, list_ssid, sizeof(list_ssid));
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "  %2u) %-32s  %4d dBm  ch=%u\r\n",
                     (unsigned)(i + 1U),
                     list_ssid,
                     (int)records[i].rssi,
                     (unsigned)records[i].primary);
            write_str(s_out_buf);
        }
    }

    write_str("Enter SSID (or number from list, blank to cancel): ");
    if (!read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, true, false) ||
        s_prompt_buf[0] == '\0') {
        write_str("Cancelled.\r\n");
        goto done;
    }

    bool is_num = true;
    unsigned idx = 0;
    for (size_t i = 0; s_prompt_buf[i] != '\0'; i++) {
        if (s_prompt_buf[i] < '0' || s_prompt_buf[i] > '9') {
            is_num = false;
            break;
        }
        idx = idx * 10U + (unsigned)(s_prompt_buf[i] - '0');
    }
    if (is_num && idx >= 1U && idx <= found) {
        strlcpy(chosen_ssid, (const char *)records[idx - 1U].ssid, sizeof(chosen_ssid));
    } else {
        if (strlen(s_prompt_buf) >= sizeof(chosen_ssid)) {
            write_str("error: invalid_wifi: SSID must be 1-32 bytes.\r\n");
            goto done;
        }
        strlcpy(chosen_ssid, s_prompt_buf, sizeof(chosen_ssid));
    }

    write_str("Enter Wi-Fi password (blank for open): ");
    if (!read_prompt_line(chosen_pass, sizeof(chosen_pass), CONSOLE_PROMPT_MS, false, true)) {
        write_str("Cancelled.\r\n");
        goto done;
    }
    if (!is_valid_wifi_pass(chosen_pass)) {
        write_str("error: invalid_wifi: Password must be empty, 8-63 characters, or 64 hex characters.\r\n");
        goto done;
    }

    char safe_ssid[33];
    (void)dks_display_sanitize(chosen_ssid, safe_ssid, sizeof(safe_ssid));
    snprintf(s_out_buf, sizeof(s_out_buf), "Testing connection to '%s' (up to 20s)...\r\n", safe_ssid);
    write_str(s_out_buf);

    const char *reason = NULL;
    err = wifi_mgr_try_join(chosen_ssid, chosen_pass, 20000, &reason);
    bool join_ok = (err == ESP_OK);
    if (!join_ok) {
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Could not join: %s. Save anyway? [y/N]: ",
                 reason ? reason : "error");
        write_str(s_out_buf);
    } else {
        wifi_status_t wifi;
        wifi_mgr_get_status(&wifi);
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Connected! IP=%s\r\nSave credentials to NVS? [y/N]: ",
                 wifi.ip_str[0] ? wifi.ip_str : "-");
        write_str(s_out_buf);
    }

    if (read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, true, false) &&
        (s_prompt_buf[0] == 'y' || s_prompt_buf[0] == 'Y')) {
        wifi_save_ctx_t wctx = { .ssid = chosen_ssid, .pass = chosen_pass };
        if (stage_config_mutation(mut_wifi_save, &wctx, true,
                                  "config_save_failed", "Failed to stage Wi-Fi credentials.")) {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "Staged WiFi \"%s\" (restart required on save).\r\n",
                     safe_ssid);
            write_str(s_out_buf);
            console_print_save_reminder();
        } else if (join_ok) {
            bridge_config_t prev_cfg;
            config_store_get(&prev_cfg);
            wifi_mgr_restore_from_config(&prev_cfg);
            mbedtls_platform_zeroize(&prev_cfg, sizeof(prev_cfg));
        }
    } else {
        if (join_ok) {
            bridge_config_t prev_cfg;
            config_store_get(&prev_cfg);
            wifi_mgr_restore_from_config(&prev_cfg);
            mbedtls_platform_zeroize(&prev_cfg, sizeof(prev_cfg));
        }
        write_str("Not saved.\r\n");
    }

done:
    mbedtls_platform_zeroize(chosen_pass, sizeof(chosen_pass));
    mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
    {
        uint32_t held = log_ring_set_dialog_active(false);
        if (held > 0U) {
            snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
            write_str(s_out_buf);
        }
    }
}

static void cmd_wifi_eap_status(void)
{
    wifi_eap_summary_t s;
    if (s_staged_eap_dirty) {
        memset(&s, 0, sizeof(s));
        if (!s_staged_eap_clear) {
            s.enabled = s_staged_eap_cfg.enabled;
            s.method = s_staged_eap_cfg.method;
            strlcpy(s.identity, s_staged_eap_cfg.identity, sizeof(s.identity));
            strlcpy(s.username, s_staged_eap_cfg.username, sizeof(s.username));
            s.pass_set = (s_staged_eap_cfg.password[0] != '\0');
        }
    } else {
        wifi_eap_get_summary(&s);
    }
    snprintf(s_out_buf, sizeof(s_out_buf),
             "EAP:       %s\r\n"
             "Method:    %s\r\n"
             "Username:  %s\r\n"
             "Identity:  %s\r\n"
             "Password:  %s\r\n",
             s.enabled ? "enabled" : "disabled",
             (s.method == WIFI_EAP_METHOD_PEAP) ? "peap" : (s.method == WIFI_EAP_METHOD_TTLS) ? "ttls" : "-",
             s.username[0] ? s.username : "-",
             s.identity[0] ? s.identity : "(anonymous)",
             s.pass_set ? "set" : "not set");
    write_str(s_out_buf);
}

static int cmd_wifi_eap_set(const char *method_s, const char *ssid, const char *user, const char *identity)
{
    wifi_eap_method_t method = WIFI_EAP_METHOD_NONE;
    if (method_s != NULL && strcasecmp(method_s, "peap") == 0) {
        method = WIFI_EAP_METHOD_PEAP;
    } else if (method_s != NULL && strcasecmp(method_s, "ttls") == 0) {
        method = WIFI_EAP_METHOD_TTLS;
    }
    if (method == WIFI_EAP_METHOD_NONE || ssid == NULL || user == NULL ||
        ssid[0] == '\0' || user[0] == '\0') {
        print_wifi_usage();
        return 1;
    }
    if (strlen(ssid) > 32U || strlen(user) > WIFI_EAP_USERNAME_MAX ||
        (identity != NULL && strlen(identity) > WIFI_EAP_IDENTITY_MAX)) {
        write_str("error: invalid_args: SSID max 32, user/identity max 64 bytes\r\n");
        return 1;
    }

    static wifi_eap_config_t eap;
    int ret = 1;
    memset(&eap, 0, sizeof(eap));
    (void)log_ring_set_dialog_active(true);

    write_str("Enter 802.1X password (hidden): ");
    /* echo off + mask off: nothing is printed; read_prompt_line bypasses linenoise history */
    if (!read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, false, false) ||
        s_prompt_buf[0] == '\0') {
        write_str("Cancelled.\r\n");
        goto done;
    }
    if (strlen(s_prompt_buf) > WIFI_EAP_PASS_MAX) {
        write_str("error: invalid_args: password max 128 bytes\r\n");
        goto done;
    }

    eap.enabled = true;
    eap.method = method;
    strlcpy(eap.username, user, sizeof(eap.username));
    if (identity != NULL) {
        strlcpy(eap.identity, identity, sizeof(eap.identity));
    }
    strlcpy(eap.password, s_prompt_buf, sizeof(eap.password));
    mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));

    wifi_save_ctx_t wctx = { .ssid = ssid, .pass = "" };
    if (!stage_config_mutation(mut_wifi_save, &wctx, true,
                               "config_save_failed", "Failed to stage Wi-Fi SSID.")) {
        goto done;
    }
    s_staged_eap_cfg = eap;
    s_staged_eap_dirty = true;
    s_staged_eap_clear = false;
    s_staged_needs_restart = true;
    write_str("Staged 802.1X Wi-Fi (restart required on save).\r\n");
    console_print_save_reminder();
    ret = 0;

done:
    mbedtls_platform_zeroize(&eap, sizeof(eap));
    mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
    {
        uint32_t held = log_ring_set_dialog_active(false);
        if (held > 0U) {
            snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
            write_str(s_out_buf);
        }
    }
    return ret;
}

static int cmd_wifi_eap_clear(void)
{
    mbedtls_platform_zeroize(&s_staged_eap_cfg, sizeof(s_staged_eap_cfg));
    s_staged_eap_dirty = true;
    s_staged_eap_clear = true;
    s_staged_needs_restart = true;
    write_str("Staged 802.1X credentials: clear (restart required on save).\r\n");
    console_print_save_reminder();
    return 0;
}

static struct {
    struct arg_str *sub;
    struct arg_str *a1;
    struct arg_str *a2;
    struct arg_str *a3;
    struct arg_str *a4;
    struct arg_str *a5;
    struct arg_end *end;
} s_wifi_args;

static int cmd_wifi_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_wifi_usage();
        return 0;
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_wifi_args);
    if (nerrors != 0) {
        print_wifi_usage();
        return 1;
    }
    if (s_wifi_args.sub->count == 0) {
        cmd_wifi_show();
        cmd_wifi_eap_status();
        return 0;
    }
    const char *sub = s_wifi_args.sub->sval[0];
    if (strcasecmp(sub, "eap") == 0) {
        const char *e1 = (s_wifi_args.a1->count > 0) ? s_wifi_args.a1->sval[0] : NULL;
        if (e1 == NULL || (strcasecmp(e1, "status") == 0 && s_wifi_args.a2->count == 0)) {
            cmd_wifi_eap_status();
            return 0;
        }
        if (strcasecmp(e1, "clear") == 0 && s_wifi_args.a2->count == 0) {
            return cmd_wifi_eap_clear();
        }
        if (strcasecmp(e1, "set") == 0) {
            return cmd_wifi_eap_set(
                (s_wifi_args.a2->count > 0) ? s_wifi_args.a2->sval[0] : NULL,
                (s_wifi_args.a3->count > 0) ? s_wifi_args.a3->sval[0] : NULL,
                (s_wifi_args.a4->count > 0) ? s_wifi_args.a4->sval[0] : NULL,
                (s_wifi_args.a5->count > 0) ? s_wifi_args.a5->sval[0] : NULL);
        }
        print_wifi_usage();
        return 1;
    }
    if (strcasecmp(sub, "setup") == 0) {
        cmd_setup_wifi();
        return 0;
    }
    if (strcasecmp(sub, "off") == 0) {
        if (!stage_config_mutation(mut_wifi_off, NULL, true, "config_save_failed",
                                   "Failed to stage Wi-Fi off.")) {
            return 1;
        }
        write_str("Staged Wi-Fi: off (restart required on save).\r\n");
        console_print_save_reminder();
        return 0;
    }
    static const char *const k_wifi_subs[] = { "setup", "off", "eap" };
    print_unknown_subcmd("wifi", sub, k_wifi_subs, sizeof(k_wifi_subs) / sizeof(k_wifi_subs[0]));
    return 1;
}

static struct {
    struct arg_str *sub;
    struct arg_end *end;
} s_ble_args;

static int cmd_ble_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_ble_usage();
        return 0;
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_ble_args);
    if (nerrors != 0) {
        print_ble_usage();
        return 1;
    }
    if (s_ble_args.sub->count == 0 || strcasecmp(s_ble_args.sub->sval[0], "status") == 0) {
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "BLE provisioning: %s\r\n",
                 prov_ble_is_running() ? "active" : "stopped");
        write_str(s_out_buf);
        return 0;
    }
    const char *sub = s_ble_args.sub->sval[0];
    if (strcasecmp(sub, "start") == 0) {
        dks_bt_manual_result_t r = prov_mgr_ble_manual_start();
        if (r == DKS_BT_MANUAL_STARTED) {
            write_str("BLE provisioning started (offline recovery).\r\n");
        } else if (r == DKS_BT_MANUAL_IGNORED_UNLINKED) {
            write_str("BLE provisioning is already active (unlinked).\r\n");
        } else {
            write_str("BLE offline recovery ignored (bridge is connected to server).\r\n");
        }
        return 0;
    }
    if (strcasecmp(sub, "stop") == 0) {
        prov_ble_stop();
        write_str("BLE provisioning stopped.\r\n");
        return 0;
    }
    static const char *const k_ble_subs[] = { "status", "start", "stop" };
    print_unknown_subcmd("ble", sub, k_ble_subs, sizeof(k_ble_subs) / sizeof(k_ble_subs[0]));
    return 1;
}
#endif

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

/* ---------------- save, discard, restart, reset-settings, factory-reset ---------------- */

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

static struct {
    struct arg_end *end;
} s_restart_args;

static int cmd_restart_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("restart");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_restart_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_restart_args.end, argv[0]);
        return 1;
    }
    dks_restart_action_t act = dks_restart_gate_check(DKS_RESTART_COMMAND);
    if (act != DKS_RESTART_PROCEED) {
        print_restart_refusal(act);
        return 1;
    }
    write_str("Restarting.\r\n");
    (void)dks_restart(DKS_RESTART_REASON_CONSOLE_CMD, DKS_RESTART_COMMAND);
    return 0;
}

static struct {
    struct arg_lit *yes;
    struct arg_end *end;
} s_reset_settings_args;

static int cmd_reset_settings_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("reset-settings");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_reset_settings_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_reset_settings_args.end, argv[0]);
        return 1;
    }

    dks_restart_action_t act = dks_restart_gate_check(DKS_RESTART_LOCAL_RESET);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
        print_restart_refusal(act);
        return 1;
    }

    if (s_reset_settings_args.yes->count == 0) {
        (void)log_ring_set_dialog_active(true);
        write_str("Type RESET within 60s to wipe settings: ");
        bool ok = read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, true, false);
        uint32_t held = log_ring_set_dialog_active(false);
        if (held > 0U) {
            snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
            write_str(s_out_buf);
        }
        if (!ok || strcmp(s_prompt_buf, "RESET") != 0) {
            mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
            write_str("Cancelled.\r\n");
            return 0;
        }
        mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
    }

    act = dks_restart_gate_check(DKS_RESTART_LOCAL_RESET);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
        print_restart_refusal(act);
        return 1;
    }
    write_str("Wiping settings and restarting...\r\n");
    (void)dks_restart_with_hook(DKS_RESTART_REASON_RESET_SETTINGS,
                                DKS_RESTART_LOCAL_RESET,
                                console_reset_settings_hook);
    return 0;
}

static struct {
    struct arg_lit *yes;
    struct arg_end *end;
} s_factory_reset_args;

static int cmd_factory_reset_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("factory-reset");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_factory_reset_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_factory_reset_args.end, argv[0]);
        return 1;
    }

    dks_restart_action_t act = dks_restart_gate_check(DKS_RESTART_LOCAL_RESET);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
        print_restart_refusal(act);
        return 1;
    }

    if (strcmp(device_identity_get_key_source(), "ecdsa_efuse") == 0) {
        write_str("Note: hardware eFuse identity (BLOCK_KEY5) is permanent and will be preserved.\r\n");
    }

    if (s_factory_reset_args.yes->count == 0) {
        (void)log_ring_set_dialog_active(true);
        write_str("Type FACTORY-RESET within 60s to wipe all NVS data: ");
        bool ok = read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, true, false);
        uint32_t held = log_ring_set_dialog_active(false);
        if (held > 0U) {
            snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
            write_str(s_out_buf);
        }
        if (!ok || strcmp(s_prompt_buf, "FACTORY-RESET") != 0) {
            mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
            write_str("Cancelled.\r\n");
            return 0;
        }
        mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
    }

    act = dks_restart_gate_check(DKS_RESTART_LOCAL_RESET);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
        print_restart_refusal(act);
        return 1;
    }
    write_str("Factory resetting and restarting...\r\n");
    (void)dks_restart_with_hook(DKS_RESTART_REASON_FACTORY_RESET,
                                DKS_RESTART_LOCAL_RESET,
                                console_factory_reset_hook);
    return 0;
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
        bool has_server = (cfg.server_url[0] != '\0');
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        if (!has_server) {
            write_str("Offline: no server URL configured. Run 'server set wss://<host>/api/bridge/v1' first.\r\n");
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

/* ---------------- uptime, rtc, ota ---------------- */

static struct {
    struct arg_end *end;
} s_uptime_args;

static int cmd_uptime_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("uptime");
    }
    if (arg_parse(argc, argv, (void **)&s_uptime_args) != 0) {
        arg_print_errors(stderr, s_uptime_args.end, argv[0]);
        return 1;
    }
    uint64_t up = (uint64_t)(esp_timer_get_time() / 1000000LL);
    int64_t now = (int64_t)time(NULL);
    char utc_buf[36];
    char local_buf[48];
    format_utc_time(now, utc_buf, sizeof(utc_buf));
    format_local_time(now, local_buf, sizeof(local_buf));
    diag_heap_info_t heap;
    diag_heap(&heap);
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Uptime:       %" PRIu64 "d %" PRIu64 "h %" PRIu64 "m %" PRIu64 "s\r\n"
             "Local Time:   %s\r\n"
             "UTC Time:     %s\r\n"
             "Reset Reason: %s\r\n"
             "Heap Int:     free=%u B\r\n"
             "Heap PSRAM:   free=%u B\r\n",
             up / 86400ULL, (up % 86400ULL) / 3600ULL, (up % 3600ULL) / 60ULL, up % 60ULL,
             local_buf, utc_buf, diag_reset_reason(),
             (unsigned)heap.internal_free_bytes, (unsigned)heap.spiram_free_bytes);
    write_str(s_out_buf);
    return 0;
}

static struct {
    struct arg_str *sub;
    struct arg_str *date;
    struct arg_str *time;
    struct arg_end *end;
} s_rtc_args;

static void cmd_rtc_status(void)
{
    bridge_config_t cfg;
    clock_trust_ntp_status_t st;
    console_get_effective_cfg(&cfg);
    clock_trust_get_ntp_status(&st);
    char utc_buf[36];
    char local_buf[48];
    char floor_buf[36];
    format_utc_time(st.now_epoch, utc_buf, sizeof(utc_buf));
    format_local_time(st.now_epoch, local_buf, sizeof(local_buf));
    format_utc_time(st.floor_epoch, floor_buf, sizeof(floor_buf));
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Local:   %s\r\n"
             "UTC:     %s\r\n"
             "Epoch:   %" PRId64 "\r\n"
             "Source:  %s\r\n"
             "Floor:   %" PRId64 " (%s)\r\n"
             "TZ:      %s\r\n",
             local_buf, utc_buf, st.now_epoch, clock_trust_get_source(),
             st.floor_epoch, floor_buf, cfg.timezone[0] ? cfg.timezone : "UTC0");
    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

static int cmd_rtc_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_rtc_usage();
        return 0;
    }
    if (arg_parse(argc, argv, (void **)&s_rtc_args) != 0) {
        print_rtc_usage();
        return 1;
    }
    if (s_rtc_args.sub->count == 0 || (strcasecmp(s_rtc_args.sub->sval[0], "status") == 0 &&
                                      s_rtc_args.date->count == 0)) {
        cmd_rtc_status();
        return 0;
    }
    const char *sub = s_rtc_args.sub->sval[0];
    if (strcasecmp(sub, "sync") == 0 && s_rtc_args.date->count == 0) {
        write_str("Syncing NTP (up to 5 s)...\r\n");
        esp_err_t err = clock_trust_sync_now(5000U);
        if (err == ESP_ERR_INVALID_STATE) {
            write_str("error: ntp_disabled: NTP is disabled (run 'ntp enable').\r\n");
            return 1;
        }
        if (err != ESP_OK) {
            write_str("NTP sync timed out (network may be offline or server unreachable).\r\n");
            return 1;
        }
        cmd_rtc_status();
        return 0;
    }
    if (strcasecmp(sub, "set") == 0) {
        int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
        char tail = 0;
        if (s_rtc_args.date->count == 0 || s_rtc_args.time->count == 0 ||
            sscanf(s_rtc_args.date->sval[0], "%d-%d-%d%c", &y, &mo, &d, &tail) != 3 ||
            sscanf(s_rtc_args.time->sval[0], "%d:%d:%d%c", &h, &mi, &s, &tail) != 3 ||
            y < 1970 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31 ||
            h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 59) {
            print_rtc_usage();
            return 1;
        }
        int64_t epoch = dks_clock_utc_to_epoch(y, mo, d, h, mi, s);
        esp_err_t err = clock_trust_set_manual_utc(epoch);
        if (err == ESP_ERR_INVALID_ARG) {
            clock_trust_ntp_status_t st;
            clock_trust_get_ntp_status(&st);
            char floor_buf[36];
            format_utc_time(st.floor_epoch, floor_buf, sizeof(floor_buf));
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "error: below_floor: time is earlier than the clock floor (%s).\r\n", floor_buf);
            write_str(s_out_buf);
            return 1;
        }
        if (err != ESP_OK) {
            write_str("error: set_failed: settimeofday failed.\r\n");
            return 1;
        }
        write_str("Clock set (UTC). If NTP is enabled it will be corrected on the next sync.\r\n");
        cmd_rtc_status();
        return 0;
    }
    static const char *const k_rtc_subs[] = { "status", "set", "sync" };
    print_unknown_subcmd("rtc", sub, k_rtc_subs, sizeof(k_rtc_subs) / sizeof(k_rtc_subs[0]));
    return 1;
}

static struct {
    struct arg_str *sub;
    struct arg_str *what;
    struct arg_end *end;
} s_ota_args;

static void format_ota_bar(char *bar, size_t bar_cap, uint8_t pct)
{
    const size_t width = 28U;
    if (bar_cap <= width) {
        if (bar_cap > 0U) {
            bar[0] = '\0';
        }
        return;
    }
    size_t filled = ((size_t)(pct > 100U ? 100U : pct) * width) / 100U;
    for (size_t i = 0; i < width; i++) {
        bar[i] = (i < filled) ? '#' : '.';
    }
    bar[width] = '\0';
}

static void console_watch_ota_progress(bool wait_for_start)
{
    ota_status_t st;
    ota_mgr_get_status(&st);

    log_ring_set_dialog_active(true);
    if (wait_for_start && !ota_mgr_is_active()) {
        int64_t wait_end_us = esp_timer_get_time() + 5000000LL;
        while (!ota_mgr_is_active() && esp_timer_get_time() < wait_end_us) {
            (void)esp_task_wdt_reset();
            uint8_t ch = 0;
            if (uart_read_bytes(CONSOLE_UART, &ch, 1, pdMS_TO_TICKS(100)) == 1 &&
                (ch == 0x03U || ch == 'q' || ch == 'Q')) {
                write_str("\r\nDetached — OTA continues in background.\r\n");
                log_ring_set_dialog_active(false);
                return;
            }
        }
    }

    if (!ota_mgr_is_active()) {
        ota_mgr_get_status(&st);
        if (st.has_last_result && !st.last_ok) {
            snprintf(s_out_buf, sizeof(s_out_buf), "OTA failed: %s\r\n", st.last_error);
            write_str(s_out_buf);
        } else {
            write_str("No OTA update in progress.\r\n");
        }
        log_ring_set_dialog_active(false);
        return;
    }

    write_str("Watching OTA progress (press Ctrl-C or q to detach)...\r\n");
    char bar[32];
    bool detached = false;
    while (true) {
        (void)esp_task_wdt_reset();
        ota_mgr_get_status(&st);
        bool active = ota_mgr_is_active();
        uint8_t pct = (strcmp(st.state, "rebooting") == 0) ? 100U : st.percent;
        format_ota_bar(bar, sizeof(bar), pct);
        uint32_t cur_kb = st.bytes_written / 1024U;
        uint32_t tot_kb = st.total_bytes / 1024U;
        if (tot_kb > 0U) {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "\r\x1b[2KOTA v%s [%s] %3u%% (%" PRIu32 "/%" PRIu32 " KB) %s",
                     st.version[0] ? st.version : "?", bar, (unsigned)pct,
                     cur_kb, tot_kb, st.state);
        } else {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "\r\x1b[2KOTA v%s [%s] %3u%% (%" PRIu32 " KB) %s",
                     st.version[0] ? st.version : "?", bar, (unsigned)pct,
                     cur_kb, st.state);
        }
        write_str(s_out_buf);

        if (strcmp(st.state, "rebooting") == 0) {
            write_str("\r\nOTA verified — restarting...\r\n");
            break;
        }
        if (!active) {
            write_str("\r\n");
            if (st.has_last_result) {
                snprintf(s_out_buf, sizeof(s_out_buf), "OTA %s%s%s\r\n",
                         st.last_ok ? "complete" : "failed",
                         st.last_ok ? "" : ": ", st.last_ok ? "" : st.last_error);
                write_str(s_out_buf);
            }
            break;
        }

        uint8_t ch = 0;
        if (uart_read_bytes(CONSOLE_UART, &ch, 1, pdMS_TO_TICKS(120)) == 1 &&
            (ch == 0x03U || ch == 'q' || ch == 'Q')) {
            detached = true;
            write_str("\r\nDetached — OTA continues in background (run \"ota watch\" to reattach).\r\n");
            break;
        }
    }
    (void)detached;
    log_ring_set_dialog_active(false);
}

static void cmd_ota_status(void)
{
    ota_status_t st;
    ota_mgr_get_status(&st);
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t img = ESP_OTA_IMG_UNDEFINED;
    if (run != NULL) {
        (void)esp_ota_get_state_partition(run, &img);
    }
    const char *img_s = (img == ESP_OTA_IMG_NEW) ? "new" :
                        (img == ESP_OTA_IMG_PENDING_VERIFY) ? "pending_verify" :
                        (img == ESP_OTA_IMG_VALID) ? "valid" :
                        (img == ESP_OTA_IMG_INVALID) ? "invalid" :
                        (img == ESP_OTA_IMG_ABORTED) ? "aborted" : "undefined";
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Firmware:   v%s\r\n"
             "Variant:    %s\r\n"
             "Partition:  %s\r\n"
             "Image:      %s%s\r\n"
             "OTA state:  %s",
             esp_app_get_description()->version, CONFIG_DKS_BOARD_VARIANT,
             run ? run->label : "?", img_s,
             ota_mgr_is_rollback_pending() ? " (rollback pending)" : "",
             st.state);
    write_str(s_out_buf);
    if (st.has_release) {
        char bar[32];
        format_ota_bar(bar, sizeof(bar), st.percent);
        snprintf(s_out_buf, sizeof(s_out_buf), " v%s [%s] %u%% (%" PRIu32 "/%" PRIu32 " KB)",
                 st.version, bar, (unsigned)st.percent,
                 st.bytes_written / 1024U, st.total_bytes / 1024U);
        write_str(s_out_buf);
    }
    write_str("\r\n");
    if (st.has_last_result) {
        snprintf(s_out_buf, sizeof(s_out_buf), "Last OTA:   %s%s%s\r\n",
                 st.last_ok ? "ok" : "failed",
                 st.last_ok ? "" : ": ", st.last_ok ? "" : st.last_error);
        write_str(s_out_buf);
    }
}

static int cmd_ota_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_ota_usage();
        return 0;
    }
    if (arg_parse(argc, argv, (void **)&s_ota_args) != 0) {
        print_ota_usage();
        return 1;
    }
    if (s_ota_args.sub->count == 0 || (strcasecmp(s_ota_args.sub->sval[0], "status") == 0 &&
                                      s_ota_args.what->count == 0)) {
        cmd_ota_status();
        return 0;
    }
    const char *sub = s_ota_args.sub->sval[0];
    if (strcasecmp(sub, "watch") == 0 && s_ota_args.what->count == 0) {
        console_watch_ota_progress(false);
        return 0;
    }
    if (strcasecmp(sub, "update") == 0) {
        if (s_ota_args.what->count != 1) {
            print_ota_usage();
            return 1;
        }
        if (ota_mgr_is_active()) {
            write_str("error: ota_busy: an OTA update is already in progress. Run \"ota watch\" or \"ota status\" to monitor it.\r\n");
            return 1;
        }
        const char *ver = s_ota_args.what->sval[0];
        if (strcasecmp(ver, "latest") == 0) {
            ver = "latest";
        }
        char msg[96];
        write_str("Requesting OTA from server (up to 5 s)...\r\n");
        esp_err_t err = ws_bridge_request_ota(ver, msg, sizeof(msg));
        snprintf(s_out_buf, sizeof(s_out_buf), "%s%s\r\n", (err == ESP_OK) ? "" : "error: ota_request: ", msg);
        write_str(s_out_buf);
        if (err == ESP_OK) {
            console_watch_ota_progress(true);
            return 0;
        }
        return 1;
    }
    static const char *const k_ota_subs[] = { "status", "update", "watch" };
    print_unknown_subcmd("ota", sub, k_ota_subs, sizeof(k_ota_subs) / sizeof(k_ota_subs[0]));
    return 1;
}

typedef struct {
    const char *name;
    const char *group;
    const char *summary;
    void (*usage_fn)(void);
    esp_console_cmd_func_t func;
    void *argtable;
    bool wireless_only;
} dks_cmd_desc_t;

static const dks_cmd_desc_t k_cmd_registry[] = {
    { "help",           "System",        "Show console commands or help for a command",           print_help_usage,           cmd_help_fn,           &s_help_args,           false },
    { "?",              "System",        "Alias for help",                                        print_qmark_usage,          cmd_qmark_fn,          &s_qmark_args,          false },
    { "id",             "System",        "Show bridge ID, variant, key source, and claim code",   print_id_usage,             cmd_id_fn,             &s_id_args,             false },
    { "claim-code",     "System",        "Show device claim code",                                print_claim_code_usage,     cmd_claim_code_fn,     &s_claim_args,          false },
    { "status",         "System",        "System, network, serial, and radio summary",            print_status_usage,         cmd_status_fn,         &s_status_args,         false },
    { "uptime",         "System",        "Uptime, clock, reset reason, and free memory",          print_uptime_usage,         cmd_uptime_fn,         &s_uptime_args,         false },
    { "diag",           "Diagnostics",   "Heap, stack, security, and crash diagnostics",          print_diag_usage,           cmd_diag_fn,           &s_diag_args,           false },
    { "tasks",          "Diagnostics",   "FreeRTOS task states, priorities, and stack free",      print_tasks_usage,          cmd_tasks_fn,          &s_tasks_args,          false },
    { "heap",           "Diagnostics",   "Internal, DMA, and PSRAM heap breakdown",               print_heap_usage,           cmd_heap_fn,           &s_heap_args,           false },
    { "nvs",            "Diagnostics",   "Dump or get NVS entries (secrets redacted)",            print_nvs_usage,            cmd_nvs_fn,            &s_nvs_args,            false },
    { "loglevel",       "Diagnostics",   "Set runtime ESP_LOG level per tag or *",                print_loglevel_usage,       cmd_loglevel_fn,       &s_loglevel_args,       false },
    { "logs",           "Diagnostics",   "Print buffered console and system logs",                print_logs_usage,           cmd_logs_fn,           &s_logs_args,           false },
    { "log",            "Diagnostics",   "Enable or disable live log output on UART0",            print_log_usage,            cmd_log_fn,            &s_log_args,            false },
    { "save",           "Configuration", "Commit staged configuration changes to NVS",              print_save_usage,           cmd_save_fn,           &s_save_args,           false },
    { "discard",        "Configuration", "Discard staged configuration changes",                  print_discard_usage,        cmd_discard_fn,        &s_discard_args,        false },
    { "net",            "Network",       "Ethernet, DNS, mDNS, syslog, watchdog, and tests",      print_net_usage,            cmd_net_fn,            &s_net_args,            false },
    { "ntp",            "Network",       "SNTP time sync and timezone",                           print_ntp_usage,            cmd_ntp_fn,            &s_ntp_args,            false },
    { "rtc",            "Network",       "Hardware clock and manual time",                        print_rtc_usage,            cmd_rtc_fn,            &s_rtc_args,            false },
    { "server",         "Network",       "Cloud WebSocket server URL",                            print_server_usage,         cmd_server_fn,         &s_server_args,         false },
    { "ota",            "Maintenance",   "Firmware version and OTA updates",                      print_ota_usage,            cmd_ota_fn,            &s_ota_args,            false },
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    { "wifi",           "Network",       "Wi-Fi setup and 802.1X EAP",                            print_wifi_usage,           cmd_wifi_fn,           &s_wifi_args,           true  },
    { "ble",            "Network",       "Offline BLE provisioning control",                      print_ble_usage,            cmd_ble_fn,            &s_ble_args,            true  },
#endif
    { "radio",          "Radio & Cloud", "USB radio status and AT commands",                      print_radio_usage,          cmd_radio_fn,          &s_radio_args,          false },
    { "login",          "Radio & Cloud", "Sign in and assign a gate",                             print_login_usage,          cmd_login_fn,          &s_login_args,          false },
    { "restart",        "Maintenance",   "Reboot the bridge",                                     print_restart_usage,        cmd_restart_fn,        &s_restart_args,        false },
    { "reset-settings", "Maintenance",   "Wipe NVS settings (keeps identity)",                    print_reset_settings_usage, cmd_reset_settings_fn, &s_reset_settings_args, false },
    { "factory-reset",  "Maintenance",   "Wipe all NVS data",                                     print_factory_reset_usage,  cmd_factory_reset_fn,  &s_factory_reset_args,  false },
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

    for (size_t i = 0; i < sizeof(k_cmd_registry) / sizeof(k_cmd_registry[0]); i++) {
#ifndef CONFIG_DKS_ENABLE_WIRELESS
        if (k_cmd_registry[i].wireless_only) {
            continue;
        }
#endif
        const char *cand = k_cmd_registry[i].name;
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
        for (size_t i = 0; i < sizeof(k_cmd_registry) / sizeof(k_cmd_registry[0]); i++) {
            const dks_cmd_desc_t *desc = &k_cmd_registry[i];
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

static int print_help_for(const char *cmd)
{
    if (cmd == NULL || cmd[0] == '\0') {
        print_help_all();
        return 0;
    }
    for (size_t i = 0; i < sizeof(k_cmd_registry) / sizeof(k_cmd_registry[0]); i++) {
        if (strcasecmp(cmd, k_cmd_registry[i].name) == 0) {
            if (k_cmd_registry[i].usage_fn != NULL) {
                k_cmd_registry[i].usage_fn();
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
    s_help_args.cmd = arg_str0(NULL, NULL, "[cmd]", "Optional command name");
    s_help_args.end = arg_end(1);

    s_qmark_args.cmd = arg_str0(NULL, NULL, "[cmd]", "Optional command name");
    s_qmark_args.end = arg_end(1);

    s_id_args.end = arg_end(1);
    s_claim_args.end = arg_end(1);
    s_status_args.end = arg_end(1);
    s_diag_args.end = arg_end(1);
    s_tasks_args.end = arg_end(1);
    s_heap_args.end = arg_end(1);

    s_nvs_args.sub = arg_str0(NULL, NULL, "<dump|get>", "Subcommand");
    s_nvs_args.a1 = arg_str0(NULL, NULL, "[namespace]", "NVS namespace");
    s_nvs_args.a2 = arg_str0(NULL, NULL, "[key]", "NVS key");
    s_nvs_args.end = arg_end(2);

    s_loglevel_args.a1 = arg_str0(NULL, NULL, "[tag|level]", "Log tag or level");
    s_loglevel_args.a2 = arg_str0(NULL, NULL, "[level]", "Log level");
    s_loglevel_args.end = arg_end(2);

    s_logs_args.end = arg_end(1);

    s_log_args.mode = arg_str1(NULL, NULL, "<on|off>", "Enable or disable UART0 live log output");
    s_log_args.end = arg_end(1);

    s_net_args.sub = arg_str0(NULL, NULL, "<dhcp|static|hostname|mdns|dns|info|ping|lookup|test|eth|syslog|watchdog>", "Subcommand");
    s_net_args.a1 = arg_str0(NULL, NULL, "[arg1]", "Argument 1");
    s_net_args.a2 = arg_str0(NULL, NULL, "[arg2]", "Argument 2");
    s_net_args.a3 = arg_str0(NULL, NULL, "[arg3]", "Argument 3");
    s_net_args.a4 = arg_str0(NULL, NULL, "[arg4]", "Argument 4");
    s_net_args.end = arg_end(2);

    s_uptime_args.end = arg_end(1);

    s_rtc_args.sub = arg_str0(NULL, NULL, "<status|set|sync>", "Subcommand");
    s_rtc_args.date = arg_str0(NULL, NULL, "[YYYY-MM-DD]", "UTC date (set)");
    s_rtc_args.time = arg_str0(NULL, NULL, "[HH:MM:SS]", "UTC time (set)");
    s_rtc_args.end = arg_end(2);

    s_ota_args.sub = arg_str0(NULL, NULL, "<status|update>", "Subcommand");
    s_ota_args.what = arg_str0(NULL, NULL, "[latest|version]", "Release to install");
    s_ota_args.end = arg_end(2);

    s_server_args.sub = arg_str0(NULL, NULL, "<set|clear>", "Subcommand");
    s_server_args.url = arg_str0(NULL, NULL, "[wss://...]", "Server WebSocket URL");
    s_server_args.end = arg_end(2);

    s_ntp_args.sub = arg_str0(NULL, NULL, "<status|server|set|clear|enable|disable|sync|tz>", "Subcommand");
    s_ntp_args.arg = arg_str0(NULL, NULL, "[host|tz]", "NTP server host or timezone");
    s_ntp_args.end = arg_end(2);

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    s_wifi_args.sub = arg_str0(NULL, NULL, "<setup|off|eap>", "Subcommand");
    s_wifi_args.a1 = arg_str0(NULL, NULL, "[arg1]", "Argument 1");
    s_wifi_args.a2 = arg_str0(NULL, NULL, "[arg2]", "Argument 2");
    s_wifi_args.a3 = arg_str0(NULL, NULL, "[arg3]", "Argument 3");
    s_wifi_args.a4 = arg_str0(NULL, NULL, "[arg4]", "Argument 4");
    s_wifi_args.a5 = arg_str0(NULL, NULL, "[arg5]", "Argument 5");
    s_wifi_args.end = arg_end(2);

    s_ble_args.sub = arg_str0(NULL, NULL, "<start|stop>", "Subcommand");
    s_ble_args.end = arg_end(1);
#endif

    s_radio_args.sub = arg_str0(NULL, NULL, "<at|recover|e220>", "Subcommand");
    s_radio_args.cmds = arg_strn(NULL, NULL, "<cmd>", 0, DKS_AT_MAX_CMDS, "AT command(s)");
    s_radio_args.end = arg_end(2);

    s_login_args.end = arg_end(1);
    s_restart_args.end = arg_end(1);

    s_save_args.no_restart = arg_lit0(NULL, "no-restart", "Commit to NVS without rebooting");
    s_save_args.end = arg_end(1);

    s_discard_args.end = arg_end(1);

    s_reset_settings_args.yes = arg_lit0("y", "yes", "Skip confirmation prompt");
    s_reset_settings_args.end = arg_end(1);

    s_factory_reset_args.yes = arg_lit0("y", "yes", "Skip confirmation prompt");
    s_factory_reset_args.end = arg_end(1);

    for (size_t i = 0; i < sizeof(k_cmd_registry) / sizeof(k_cmd_registry[0]); i++) {
        const dks_cmd_desc_t *desc = &k_cmd_registry[i];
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

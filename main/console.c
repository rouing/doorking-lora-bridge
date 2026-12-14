#include "console.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "sdkconfig.h"
#include "bridge_proto.h"
#include "clock_trust.h"
#include "config_store.h"
#include "device_identity.h"
#include "diag.h"
#include "dks_at_profile.h"
#include "dks_cfg_validate.h"
#include "dks_console_menu.h"
#include "dks_console_parse.h"
#include "dks_proto_msg.h"
#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "eth_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "log_ring.h"
#include "mbedtls/platform_util.h"
#include "prov_mgr.h"
#include "radio_txn.h"
#include "restart_gate.h"
#include "usb_serial_host.h"
#include "ws_bridge.h"

#ifdef CONFIG_DKS_ENABLE_WIRELESS
#include "prov_ble.h"
#include "wifi_mgr.h"
#endif

static const char *TAG = "console";

#define CONSOLE_UART        UART_NUM_0
#define CONSOLE_NDJSON_MAX  2048
#define CONSOLE_RESP_BUF    1024
#define CONSOLE_OUT_BUF     2048
#define CONSOLE_PROMPT_MS   60000U

static char s_line_buf[CONSOLE_NDJSON_MAX + 1];
static char s_resp_buf[CONSOLE_RESP_BUF];
static char s_out_buf[CONSOLE_OUT_BUF];
static char s_prompt_buf[128];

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

static void write_str(const char *s)
{
    log_ring_write_console(s);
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

static bool s_prev_cr = false;

static bool read_prompt_line(char *buf, size_t buf_size, uint32_t timeout_ms, bool echo_input, bool mask_input)
{
    if (!buf || buf_size < 2) {
        return false;
    }
    size_t len = 0;
    int64_t deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000LL;

    while (esp_timer_get_time() < deadline_us) {
        (void)esp_task_wdt_reset();
        uint8_t ch = 0;
        int n = uart_read_bytes(CONSOLE_UART, &ch, 1, pdMS_TO_TICKS(200));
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
            if (len + 1 < buf_size) {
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

static void cmd_help(void)
{
    write_str(
        "Commands:\r\n"
        "  help, ?                            Show this help\r\n"
        "  id                                 Show bridge ID, key source, and claim code\r\n"
        "  claim-code                         Show RAM claim code (if unlinked)\r\n"
        "  status                             Show system, network, serial, and radio status\r\n"
        "  net                                Show Ethernet configuration and link\r\n"
        "  net dhcp                           Set Ethernet to DHCP\r\n"
        "  net static <ip> <mask> [gw] [dns]  Set static Ethernet IPv4\r\n"
        "  net hostname [name]                Show or set DHCP/LwIP hostname\r\n"
        "  net mdns hostname [name]           Show or set mDNS hostname\r\n"
        "  net mdns enable|disable            Enable or disable mDNS responder\r\n"
#ifdef CONFIG_DKS_ENABLE_WIRELESS
        "  wifi                               Show Wi-Fi status\r\n"
        "  wifi setup                         Interactive Wi-Fi scan and test join\r\n"
        "  wifi off                           Clear saved Wi-Fi credentials\r\n"
        "  ble start                          Start offline BLE provisioning\r\n"
        "  ble stop                           Stop BLE provisioning\r\n"
#endif
        "  server                             Show server URL and state\r\n"
        "  server set <wss://...>             Set server URL\r\n"
        "  server clear                       Clear server URL\r\n"
        "  ntp [status|server <host>|clear|enable|disable|sync|tz [tz]]\r\n"
        "                                     Show or configure NTP/SNTP and timezone\r\n"
        "  login                              Sign in via device code and assign bridge to a gate\r\n"
        "  radio                              Show radio state and USB stick info\r\n"
        "  radio at <cmd1> [cmd2 ...]         Run AT command transaction (RCT)\r\n"
        "  radio recover                      Probe/recover radio AT mode\r\n"
        "  restart                            Restart bridge (gated by active session/RCT)\r\n"
        "  reset-settings [--yes]             Wipe NVS settings (keeps identity key)\r\n"
        "  factory-reset [--yes]              Wipe all NVS data (preserves eFuse key)\r\n"
        "  log on|off                         Enable/disable live log output on UART0\r\n"
    );
}

static void cmd_id(void)
{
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
}

static void cmd_claim_code(void)
{
    bridge_config_t cfg;
    config_store_get(&cfg);

    if (cfg.linked) {
        write_str("Device is already linked.\r\n");
        return;
    }

    char code[10];
    if (!ws_bridge_get_claim_code(code)) {
        write_str("Claim Code: (unavailable)\r\n");
        return;
    }

    snprintf(s_out_buf, sizeof(s_out_buf), "Claim Code: %s\r\n", code);
    write_str(s_out_buf);
}

static void cmd_status(void)
{
    bridge_config_t cfg;
    eth_status_t eth;
    ws_bridge_status_t ws;
    usb_host_status_t usb;
    diag_heap_info_t heap;
    diag_crash_summary_t crash;

    config_store_get(&cfg);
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
}

static void cmd_net_show(void)
{
    bridge_config_t cfg;
    eth_status_t eth;
    config_store_get(&cfg);
    eth_mgr_get_status(&eth);

    snprintf(s_out_buf, sizeof(s_out_buf),
             "Hostname: %s\r\n"
             "Mode:     %s\r\n"
             "Link:     %s (%u Mbps %s)\r\n"
             "IP:       %s\r\n"
             "MAC:      %s\r\n"
             "Static:   ip=%s mask=%s gw=%s dns=%s\r\n",
             cfg.hostname,
             cfg.eth_use_static ? "static" : "dhcp",
             eth.link_up ? "up" : "down",
             (unsigned)eth.speed_mbps,
             eth.full_duplex ? "FD" : "HD",
             eth.has_ip ? eth.ip_str : "-",
             eth.mac_str[0] ? eth.mac_str : "-",
             cfg.eth_ip[0] ? cfg.eth_ip : "-",
             cfg.eth_netmask[0] ? cfg.eth_netmask : "-",
             cfg.eth_gateway[0] ? cfg.eth_gateway : "-",
             cfg.eth_dns[0] ? cfg.eth_dns : "-");
    write_str(s_out_buf);
}

typedef struct {
    const dks_console_cmd_t *cmd;
} cfg_mut_ctx_t;

static esp_err_t mut_net_dhcp(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->eth_use_static = false;
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_static(bridge_config_t *cfg, void *ctx)
{
    const dks_console_cmd_t *cmd = ((cfg_mut_ctx_t *)ctx)->cmd;
    if (strlen(cmd->args.net_static.ip) >= sizeof(cfg->eth_ip) ||
        strlen(cmd->args.net_static.mask) >= sizeof(cfg->eth_netmask) ||
        (cmd->args.net_static.has_gw && strlen(cmd->args.net_static.gw) >= sizeof(cfg->eth_gateway)) ||
        (cmd->args.net_static.has_dns && strlen(cmd->args.net_static.dns) >= sizeof(cfg->eth_dns))) {
        return ESP_ERR_INVALID_SIZE;
    }
    cfg->eth_use_static = true;
    strlcpy(cfg->eth_ip, cmd->args.net_static.ip, sizeof(cfg->eth_ip));
    strlcpy(cfg->eth_netmask, cmd->args.net_static.mask, sizeof(cfg->eth_netmask));
    if (cmd->args.net_static.has_gw) {
        strlcpy(cfg->eth_gateway, cmd->args.net_static.gw, sizeof(cfg->eth_gateway));
    } else {
        cfg->eth_gateway[0] = '\0';
    }
    if (cmd->args.net_static.has_dns) {
        strlcpy(cfg->eth_dns, cmd->args.net_static.dns, sizeof(cfg->eth_dns));
    } else {
        cfg->eth_dns[0] = '\0';
    }
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_hostname(bridge_config_t *cfg, void *ctx)
{
    const dks_console_cmd_t *cmd = ((cfg_mut_ctx_t *)ctx)->cmd;
    if (strlen(cmd->args.net_hostname.hostname) >= sizeof(cfg->hostname)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(cfg->hostname, cmd->args.net_hostname.hostname, sizeof(cfg->hostname));
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_mdns_hostname(bridge_config_t *cfg, void *ctx)
{
    const dks_console_cmd_t *cmd = ((cfg_mut_ctx_t *)ctx)->cmd;
    if (strlen(cmd->args.net_mdns_hostname.hostname) >= sizeof(cfg->mdns_hostname)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (!dks_hostname_valid(cmd->args.net_mdns_hostname.hostname)) {
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(cfg->mdns_hostname, cmd->args.net_mdns_hostname.hostname, sizeof(cfg->mdns_hostname));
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

static esp_err_t mut_server_set(bridge_config_t *cfg, void *ctx)
{
    const dks_console_cmd_t *cmd = ((cfg_mut_ctx_t *)ctx)->cmd;
    if (strlen(cmd->args.server_set.url) >= sizeof(cfg->server_url)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(cfg->server_url, cmd->args.server_set.url, sizeof(cfg->server_url));
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_server_clear(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    strlcpy(cfg->server_url, CONFIG_DKS_DEFAULT_SERVER_URL, sizeof(cfg->server_url));
    return ESP_OK;
}

static esp_err_t mut_ntp_server(bridge_config_t *cfg, void *ctx)
{
    const dks_console_cmd_t *cmd = ((cfg_mut_ctx_t *)ctx)->cmd;
    if (strlen(cmd->args.ntp_server) >= sizeof(cfg->ntp_server)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(cfg->ntp_server, cmd->args.ntp_server, sizeof(cfg->ntp_server));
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

static void cmd_ntp_status(void)
{
    bridge_config_t cfg;
    clock_trust_ntp_status_t st;
    config_store_get(&cfg);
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
}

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

static void apply_config_update_with_restart(config_store_mutator_t mut,
                                             void *ctx,
                                             const char *err_code,
                                             const char *err_msg)
{
    dks_restart_action_t act = dks_restart_gate_reserve(DKS_RESTART_COMMAND);
    if (act != DKS_RESTART_PROCEED) {
        print_restart_refusal(act);
        return;
    }

    esp_err_t upd = config_store_update(mut, ctx);
    if (upd != ESP_OK) {
        dks_restart_gate_release();
        if (upd == ESP_ERR_INVALID_STATE) {
            write_str("error: busy: A server/network trial is in progress; try again when it ends.\r\n");
            return;
        }
        snprintf(s_out_buf, sizeof(s_out_buf), "error: %s: %s\r\n", err_code, err_msg);
        write_str(s_out_buf);
        return;
    }

    write_str("Saved. Restarting in 2 s.\r\n");
    (void)dks_restart_gate_commit_ms(DKS_RESTART_REASON_CONSOLE_CMD, 2000);
}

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
    config_store_get(&cfg);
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
        dks_restart_action_t act = dks_restart_gate_reserve(DKS_RESTART_COMMAND);
        if (act != DKS_RESTART_PROCEED) {
            if (join_ok) {
                bridge_config_t prev_cfg;
                config_store_get(&prev_cfg);
                wifi_mgr_restore_from_config(&prev_cfg);
                mbedtls_platform_zeroize(&prev_cfg, sizeof(prev_cfg));
            }
            print_restart_refusal(act);
            goto done;
        }
        wifi_save_ctx_t wctx = { .ssid = chosen_ssid, .pass = chosen_pass };
        esp_err_t save_err = config_store_update(mut_wifi_save, &wctx);
        if (save_err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "Saved WiFi \"%s\". Restarting in 2 s.\r\n",
                     safe_ssid);
            write_str(s_out_buf);
            (void)dks_restart_gate_commit_ms(DKS_RESTART_REASON_CONSOLE_CMD, 2000);
        } else {
            dks_restart_gate_release();
            if (join_ok) {
                bridge_config_t prev_cfg;
                config_store_get(&prev_cfg);
                wifi_mgr_restore_from_config(&prev_cfg);
                mbedtls_platform_zeroize(&prev_cfg, sizeof(prev_cfg));
            }
            if (save_err == ESP_ERR_INVALID_STATE) {
                write_str("error: busy: A server/network trial is in progress; try again when it ends.\r\n");
            } else {
                write_str("error: config_save_failed: Failed to save Wi-Fi credentials.\r\n");
            }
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
        if (held > 0) {
            snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
            write_str(s_out_buf);
        }
    }
}
#endif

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

/* Print a radio reply line by line; control bytes (incl. ESC/C1) are stripped per line. */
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

static void cmd_login(void)
{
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
        return;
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
}

static void handle_human_command(const dks_console_cmd_t *cmd)
{
    switch (cmd->kind) {
    case DKS_CMD_HELP:
        cmd_help();
        break;
    case DKS_CMD_ID:
        cmd_id();
        break;
    case DKS_CMD_CLAIM_CODE:
        cmd_claim_code();
        break;
    case DKS_CMD_STATUS:
        cmd_status();
        break;
    case DKS_CMD_NET_SHOW:
        cmd_net_show();
        break;
    case DKS_CMD_NET_DHCP:
        apply_config_update_with_restart(mut_net_dhcp, NULL, "config_save_failed",
                                         "Failed to save DHCP configuration.");
        break;
    case DKS_CMD_NET_STATIC: {
        cfg_mut_ctx_t ctx = { .cmd = cmd };
        apply_config_update_with_restart(mut_net_static, &ctx, "invalid_config",
                                         "Invalid static IPv4 configuration.");
        break;
    }
    case DKS_CMD_NET_HOSTNAME: {
        if (cmd->args.net_hostname.hostname[0] == '\0') {
            bridge_config_t cfg;
            config_store_get(&cfg);
            char buf[64];
            snprintf(buf, sizeof(buf), "hostname: %s\r\n", cfg.hostname);
            write_str(buf);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        } else {
            cfg_mut_ctx_t ctx = { .cmd = cmd };
            apply_config_update_with_restart(mut_net_hostname, &ctx, "invalid_hostname",
                                             "Invalid hostname.");
        }
        break;
    }
    case DKS_CMD_NET_MDNS_HOSTNAME: {
        if (cmd->args.net_mdns_hostname.hostname[0] == '\0') {
            bridge_config_t cfg;
            config_store_get(&cfg);
            const char *eff = cfg.mdns_hostname[0] ? cfg.mdns_hostname : cfg.hostname;
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "mDNS: %s (%s%s)\r\n",
                     cfg.mdns_enabled ? "enabled" : "disabled",
                     eff,
                     cfg.mdns_hostname[0] ? "" : " (inherits net hostname)");
            write_str(s_out_buf);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        } else {
            cfg_mut_ctx_t ctx = { .cmd = cmd };
            apply_config_update_with_restart(mut_net_mdns_hostname, &ctx, "invalid_hostname",
                                             "Invalid mDNS hostname.");
        }
        break;
    }
    case DKS_CMD_NET_MDNS_ENABLE:
        apply_config_update_with_restart(mut_net_mdns_enable, NULL, "config_save_failed",
                                         "Failed to save mDNS configuration.");
        break;
    case DKS_CMD_NET_MDNS_DISABLE:
        apply_config_update_with_restart(mut_net_mdns_disable, NULL, "config_save_failed",
                                         "Failed to save mDNS configuration.");
        break;
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    case DKS_CMD_WIFI_SHOW:
        cmd_wifi_show();
        break;
    case DKS_CMD_WIFI_OFF:
        apply_config_update_with_restart(mut_wifi_off, NULL, "config_save_failed",
                                         "Failed to clear Wi-Fi credentials.");
        break;
    case DKS_CMD_WIFI_SETUP:
        cmd_setup_wifi();
        break;
    case DKS_CMD_BLE_START: {
        dks_bt_manual_result_t r = prov_mgr_ble_manual_start();
        if (r == DKS_BT_MANUAL_STARTED) {
            write_str("BLE provisioning started (offline recovery).\r\n");
        } else if (r == DKS_BT_MANUAL_IGNORED_UNLINKED) {
            write_str("BLE provisioning is already active (unlinked).\r\n");
        } else {
            write_str("BLE offline recovery ignored (bridge is connected to server).\r\n");
        }
        break;
    }
    case DKS_CMD_BLE_STOP:
        prov_ble_stop();
        write_str("BLE provisioning stopped.\r\n");
        break;
#endif
    case DKS_CMD_SERVER_SHOW: {
        bridge_config_t cfg;
        config_store_get(&cfg);
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Server URL: %s\r\nStage:      %s\r\nState:      %s\r\n",
                 cfg.server_url[0] ? cfg.server_url : "(not set)",
                 ws_bridge_get_server_stage(),
                 ws_bridge_get_server_state());
        write_str(s_out_buf);
        break;
    }
    case DKS_CMD_SERVER_SET: {
        cfg_mut_ctx_t ctx = { .cmd = cmd };
        apply_config_update_with_restart(mut_server_set, &ctx, "invalid_server_url",
                                         "Invalid or disallowed server URL.");
        break;
    }
    case DKS_CMD_SERVER_CLEAR:
        apply_config_update_with_restart(mut_server_clear, NULL, "config_save_failed",
                                         "Failed to clear server URL.");
        break;
    case DKS_CMD_RADIO_SHOW:
        cmd_radio_show();
        break;
    case DKS_CMD_RADIO_AT: {
        const char *ptrs[DKS_AT_MAX_CMDS] = { NULL };
        for (size_t i = 0; i < cmd->args.radio_at.count && i < DKS_AT_MAX_CMDS; i++) {
            ptrs[i] = cmd->args.radio_at.cmds[i];
        }
        cmd_radio_txn(ptrs, cmd->args.radio_at.count);
        break;
    }
    case DKS_CMD_RADIO_RECOVER:
        cmd_radio_txn(NULL, 0);
        break;
    case DKS_CMD_RESTART: {
        dks_restart_action_t act = dks_restart_gate_check(DKS_RESTART_COMMAND);
        if (act != DKS_RESTART_PROCEED) {
            print_restart_refusal(act);
            break;
        }
        write_str("Restarting.\r\n");
        (void)dks_restart(DKS_RESTART_REASON_CONSOLE_CMD, DKS_RESTART_COMMAND);
        break;
    }
    case DKS_CMD_RESET_SETTINGS: {
        dks_restart_action_t act = dks_restart_gate_check(DKS_RESTART_LOCAL_RESET);
        if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
            print_restart_refusal(act);
            break;
        }
        if (!cmd->args.reset.yes) {
            (void)log_ring_set_dialog_active(true);
            write_str("Type RESET within 60s to wipe settings: ");
            bool ok = read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, true, false);
            uint32_t held = log_ring_set_dialog_active(false);
            if (held > 0) {
                snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
                write_str(s_out_buf);
            }
            if (!ok || strcmp(s_prompt_buf, "RESET") != 0) {
                mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
                write_str("Cancelled.\r\n");
                break;
            }
            mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
        }
        act = dks_restart_gate_check(DKS_RESTART_LOCAL_RESET);
        if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
            print_restart_refusal(act);
            break;
        }
        write_str("Wiping settings and restarting...\r\n");
        (void)dks_restart_with_hook(DKS_RESTART_REASON_RESET_SETTINGS,
                                    DKS_RESTART_LOCAL_RESET,
                                    console_reset_settings_hook);
        break;
    }
    case DKS_CMD_FACTORY_RESET: {
        dks_restart_action_t act = dks_restart_gate_check(DKS_RESTART_LOCAL_RESET);
        if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
            print_restart_refusal(act);
            break;
        }
        if (strcmp(device_identity_get_key_source(), "ecdsa_efuse") == 0) {
            write_str("Note: hardware eFuse identity (BLOCK_KEY5) is permanent and will be preserved.\r\n");
        }
        if (!cmd->args.reset.yes) {
            (void)log_ring_set_dialog_active(true);
            write_str("Type FACTORY-RESET within 60s to wipe all NVS data: ");
            bool ok = read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, true, false);
            uint32_t held = log_ring_set_dialog_active(false);
            if (held > 0) {
                snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
                write_str(s_out_buf);
            }
            if (!ok || strcmp(s_prompt_buf, "FACTORY-RESET") != 0) {
                mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
                write_str("Cancelled.\r\n");
                break;
            }
            mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
        }
        act = dks_restart_gate_check(DKS_RESTART_LOCAL_RESET);
        if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
            print_restart_refusal(act);
            break;
        }
        write_str("Factory resetting and restarting...\r\n");
        (void)dks_restart_with_hook(DKS_RESTART_REASON_FACTORY_RESET,
                                    DKS_RESTART_LOCAL_RESET,
                                    console_factory_reset_hook);
        break;
    }
    case DKS_CMD_LOG_ON:
        log_ring_set_uart_enabled(true);
        write_str("UART log output enabled.\r\n");
        break;
    case DKS_CMD_LOG_OFF:
        log_ring_set_uart_enabled(false);
        write_str("UART log output disabled.\r\n");
        break;
    case DKS_CMD_LOGIN:
        cmd_login();
        break;
    case DKS_CMD_NTP_STATUS:
        cmd_ntp_status();
        break;
    case DKS_CMD_NTP_SERVER: {
        cfg_mut_ctx_t ctx = { .cmd = cmd };
        esp_err_t upd = config_store_update(mut_ntp_server, &ctx);
        if (upd != ESP_OK) {
            print_cfg_update_err(upd, "invalid_ntp_server",
                                 "Invalid NTP server (must be hostname/IPv4, max 64 chars).");
            break;
        }
        bridge_config_t cfg;
        config_store_get(&cfg);
        clock_trust_reconfigure_sntp(cfg.ntp_enabled, cfg.ntp_server);
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "NTP server set to %s.\r\n",
                 cfg.ntp_server[0] ? cfg.ntp_server : "pool.ntp.org");
        write_str(s_out_buf);
        break;
    }
    case DKS_CMD_NTP_ENABLE: {
        esp_err_t upd = config_store_update(mut_ntp_enable, NULL);
        if (upd != ESP_OK) {
            print_cfg_update_err(upd, "config_save_failed", "Failed to enable NTP.");
            break;
        }
        bridge_config_t cfg;
        config_store_get(&cfg);
        clock_trust_reconfigure_sntp(true, cfg.ntp_server);
        write_str("NTP enabled.\r\n");
        break;
    }
    case DKS_CMD_NTP_DISABLE: {
        esp_err_t upd = config_store_update(mut_ntp_disable, NULL);
        if (upd != ESP_OK) {
            print_cfg_update_err(upd, "config_save_failed", "Failed to disable NTP.");
            break;
        }
        bridge_config_t cfg;
        config_store_get(&cfg);
        clock_trust_reconfigure_sntp(false, cfg.ntp_server);
        write_str("NTP disabled.\r\n");
        break;
    }
    case DKS_CMD_NTP_SYNC: {
        write_str("Syncing NTP (up to 5 s)...\r\n");
        esp_err_t err = clock_trust_sync_now(5000U);
        if (err == ESP_ERR_INVALID_STATE) {
            write_str("error: ntp_disabled: NTP is disabled (run 'ntp enable').\r\n");
        } else if (err == ESP_OK) {
            char utc_buf[36];
            format_utc_time((int64_t)time(NULL), utc_buf, sizeof(utc_buf));
            snprintf(s_out_buf, sizeof(s_out_buf), "Synced: %s\r\n", utc_buf);
            write_str(s_out_buf);
        } else {
            write_str("NTP sync timed out (network may be offline or server unreachable).\r\n");
        }
        break;
    }
    case DKS_CMD_NTP_TZ: {
        if (cmd->args.ntp_tz[0] == '\0') {
            bridge_config_t cfg;
            config_store_get(&cfg);
            char local_buf[48];
            format_local_time((int64_t)time(NULL), local_buf, sizeof(local_buf));
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "Timezone:   %s\r\nLocal Time: %s\r\n",
                     cfg.timezone[0] ? cfg.timezone : "UTC0",
                     local_buf);
            write_str(s_out_buf);
        } else {
            char posix_tz[65];
            if (!clock_trust_resolve_tz(cmd->args.ntp_tz, posix_tz, sizeof(posix_tz))) {
                write_str("error: invalid_tz: Unknown timezone or invalid POSIX TZ string.\r\n");
                break;
            }
            esp_err_t upd = config_store_update(mut_ntp_tz, posix_tz);
            if (upd != ESP_OK) {
                print_cfg_update_err(upd, "invalid_tz", "Failed to save timezone.");
                break;
            }
            clock_trust_apply_tz(posix_tz);
            char local_buf[48];
            format_local_time((int64_t)time(NULL), local_buf, sizeof(local_buf));
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "Timezone set to %s (local: %s).\r\n",
                     posix_tz, local_buf);
            write_str(s_out_buf);
        }
        break;
    }
    case DKS_CMD_LINE_TOO_LONG:
        write_str("error: line_too_long\r\n");
        break;
    case DKS_CMD_INVALID_ARGS:
        write_str("error: invalid_args\r\n");
        break;
    case DKS_CMD_UNKNOWN:
        write_str("error: unknown_command (type 'help')\r\n");
        break;
    case DKS_CMD_EMPTY:
    default:
        break;
    }
}

static void console_task(void *arg)
{
    (void)arg;

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    const bool wireless_enabled = true;
#else
    const bool wireless_enabled = false;
#endif

    size_t line_len = 0;
    size_t leading_spaces = 0;
    bool seen_nonblank = false;
    bool suppress_echo = false;
    bool overflow = false;

    bool wdt_subscribed = (esp_task_wdt_add(NULL) == ESP_OK);
    (void)wdt_subscribed;

    while (true) {
        (void)esp_task_wdt_reset();

        uint8_t chunk[64];
        int n = uart_read_bytes(CONSOLE_UART, chunk, sizeof(chunk), pdMS_TO_TICKS(200));
        if (n <= 0) {
            continue;
        }

        for (int i = 0; i < n; i++) {
            char c = (char)chunk[i];

            if (c == '\n' && s_prev_cr) {
                s_prev_cr = false;
                continue;
            }
            s_prev_cr = (c == '\r');

            if (c == '\r' || c == '\n') {
                if (!suppress_echo && seen_nonblank) {
                    write_bytes_raw("\r\n", 2);
                }

                size_t max_allowed = suppress_echo ? CONSOLE_NDJSON_MAX : DKS_CONSOLE_LINE_MAX;
                if (overflow || line_len > max_allowed) {
                    if (suppress_echo) {
                        write_str("{\"ok\":false,\"error\":\"request_too_large\"}\r\n");
                    } else {
                        write_str("error: line_too_long\r\n");
                        write_str("dks> ");
                    }
                } else if (line_len > 0) {
                    s_line_buf[line_len] = '\0';
                    if (suppress_echo) {
                        const char *p = s_line_buf;
                        while (*p == ' ' || *p == '\t') {
                            p++;
                        }
                        if (prov_mgr_handle_json(PROV_CARRIER_UART, p, s_resp_buf, sizeof(s_resp_buf) - 2) != ESP_OK) {
                            snprintf(s_resp_buf, sizeof(s_resp_buf) - 2, "{\"ok\":false,\"error\":\"internal_error\"}");
                        }
                        size_t rlen = strlen(s_resp_buf);
                        s_resp_buf[rlen++] = '\n';
                        s_resp_buf[rlen] = '\0';
                        write_str(s_resp_buf);
                    } else {
                        dks_console_cmd_t cmd;
                        (void)dks_console_parse(s_line_buf, wireless_enabled, &cmd);
                        handle_human_command(&cmd);
                        write_str("dks> ");
                    }
                } else if (!suppress_echo) {
                    write_str("dks> ");
                }

                line_len = 0;
                leading_spaces = 0;
                seen_nonblank = false;
                suppress_echo = false;
                overflow = false;
                continue;
            }

            if (c == 0x08 || c == 0x7F) {
                if (line_len > 0) {
                    line_len--;
                    if (!seen_nonblank && leading_spaces > 0) {
                        leading_spaces--;
                    } else if (seen_nonblank && !suppress_echo) {
                        write_bytes_raw("\b \b", 3);
                    }
                    if (line_len == 0) {
                        seen_nonblank = false;
                        suppress_echo = false;
                        leading_spaces = 0;
                    }
                }
                continue;
            }

            if ((unsigned char)c < 0x20 || (unsigned char)c >= 0x7F) {
                continue;
            }

            if (!seen_nonblank) {
                if (c == ' ' || c == '\t') {
                    leading_spaces++;
                } else if (c == '{') {
                    seen_nonblank = true;
                    suppress_echo = true;
                } else {
                    seen_nonblank = true;
                    suppress_echo = false;
                    for (size_t s = 0; s < leading_spaces; s++) {
                        write_bytes_raw(" ", 1);
                    }
                    write_bytes_raw(&c, 1);
                }
            } else if (!suppress_echo) {
                write_bytes_raw(&c, 1);
            }

            size_t max_allowed = suppress_echo ? CONSOLE_NDJSON_MAX : DKS_CONSOLE_LINE_MAX;
            if (line_len < max_allowed) {
                s_line_buf[line_len++] = c;
            } else {
                overflow = true;
            }
        }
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
        esp_err_t err = uart_driver_install(CONSOLE_UART, 2048, 0, 0, NULL, 0);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "uart_driver_install(UART0) failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    if (xTaskCreate(console_task, "console", 8192, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "USB-C UART0 console ready (115200 8N1)");
    return ESP_OK;
}

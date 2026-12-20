#pragma once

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

#define CONSOLE_UART        UART_NUM_0
#define CONSOLE_LINE_MAX    256U
#define CONSOLE_NDJSON_MAX  2048U
#define CONSOLE_RESP_BUF    1024U
#define CONSOLE_OUT_BUF     2048U
#define CONSOLE_PROMPT_MS   60000U

typedef struct {
    const char *name;
    const char *group;
    const char *summary;
    void (*usage_fn)(void);
    esp_console_cmd_func_t func;
    void *argtable;
    bool wireless_only;
} dks_cmd_desc_t;

/* Shared static output and prompt buffers (used only on console_task) */
extern char s_out_buf[CONSOLE_OUT_BUF];
extern char s_prompt_buf[128];

/* Core staged-configuration helpers (defined in console.c) */
bool console_has_staged_changes(void);
void console_get_effective_cfg(bridge_config_t *out);
void console_stage_begin(void);
void console_stage_mark_needs_restart(void);
#ifdef CONFIG_DKS_ENABLE_WIRELESS
void console_stage_eap_set(const wifi_eap_config_t *cfg);
void console_stage_eap_clear(void);
bool console_stage_eap_get(bool *out_clear, wifi_eap_config_t *out_cfg);
#endif

/* Core I/O, prompt, reset, and formatting helpers (defined in console.c) */
const char *console_prompt(void);
void write_str(const char *s);
void console_print_save_reminder(void);
void write_bytes_raw(const char *s, size_t len);
bool read_prompt_line(char *buf, size_t buf_size, uint32_t timeout_ms, bool echo_input, bool mask_input);
void console_reset_settings_hook(void);
void console_factory_reset_hook(void);
void print_cfg_update_err(esp_err_t err, const char *err_code, const char *err_msg);
void print_restart_refusal(dks_restart_action_t act);
bool stage_config_mutation(config_store_mutator_t mut,
                           void *ctx,
                           bool needs_restart,
                           const char *err_code,
                           const char *err_msg);
void format_utc_time(int64_t epoch_s, char *buf, size_t cap);
void format_local_time(int64_t epoch_s, char *buf, size_t cap);
bool has_help_flag(int argc, char **argv);
void print_unknown_subcmd(const char *cmd,
                          const char *subcmd,
                          const char *const *candidates,
                          size_t count);
int print_help_for(const char *cmd);
void console_register_cmd(const dks_cmd_desc_t *desc);

/* Split command module entrypoints */
void console_net_register_commands(void);
void console_diag_register_commands(void);
esp_err_t console_radio_init_sync(void);
void console_radio_register_commands(void);

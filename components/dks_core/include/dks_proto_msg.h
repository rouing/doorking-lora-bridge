#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "dks_cfg_validate.h"
#include "dks_console_menu.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_FIXED_SERIAL_BAUD DKS_FIXED_BAUD_RATE

typedef struct {
    const char *firmware;
    const char *board;
    const char *board_variant;
    const char *chip_rev;
    const char *key_source;
    const char *link;
    bool serial_ready;
    bool linked;
    uint32_t local_user_gen;
    const char *claim_code_hash; /* Emitted only when !linked and non-empty */
    bool wireless_enabled;
    bool local_auth_enabled;
    bool console_auth_enabled;
    bool ota_enabled;
    int ext_led_gpio;
    int ext_btn_gpio;
} dks_hello_params_t;

typedef struct {
    bool serial_ready;
    bool is_wifi;
    int wifi_rssi;
    uint64_t uptime_s;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
    uint64_t dropped;
    const char *radio;
    bool linked;
    uint32_t local_user_gen;
} dks_status_params_t;

/* Check JSON nesting depth ({ and [ outside string literals) against max_depth. */
bool dks_json_check_depth(const char *json, size_t max_depth);
bool dks_json_check_depth_len(const char *json, size_t len, size_t max_depth);

/* Sanitize a display string by stripping C0 (<0x20), DEL (0x7F), and C1 (0x80..0x9F) bytes. */
size_t dks_display_sanitize(const char *src, char *dst, size_t dst_cap);

/* Parse a JSON integer strictly in [0, UINT32_MAX]. Rejects negatives, >= 2^32, floats, strings, bools. */
bool dks_proto_parse_u32(const cJSON *item, uint32_t *out);

/* Parse a session id JSON integer strictly in [1, UINT32_MAX]. */
bool dks_proto_parse_session_id(const cJSON *id_item, uint32_t *out_id);

/* Build "Authorization: DKS-Bridge <device_id>\r\n" header line. */
bool dks_proto_build_auth_header(const char *device_id, char *out, size_t out_size);

/* Build cJSON objects for device->server control messages. Caller owns returned cJSON*. */
cJSON *dks_proto_build_hello(const dks_hello_params_t *p);
cJSON *dks_proto_build_status(const dks_status_params_t *p);
cJSON *dks_proto_build_session_ack(uint32_t session_id, const char *state);
cJSON *dks_proto_build_credit(uint32_t session_id, uint32_t written);
cJSON *dks_proto_build_ota_progress(
    const char *release_id,
    uint32_t bytes_written,
    uint32_t total_bytes,
    uint8_t percent);
cJSON *dks_proto_build_ota_result(
    const char *release_id,
    bool ok,
    const char *error,
    bool restarting);

/* DC-24 Console device-code sign-in & gate assignment messages. */
typedef struct {
    uint32_t id;
    char code[32];
    char url[256];
    uint32_t expires_in_s;
} dks_console_auth_challenge_t;

typedef struct {
    uint32_t id;
    bool ok;
    char status[16];
    char error[64];
    char username[65];
    size_t gate_count;
    size_t total_gates;
    bool gates_truncated;
    dks_menu_gate_t gates[DKS_MENU_MAX_GATES];
} dks_console_auth_result_t;

typedef struct {
    uint32_t id;
    bool ok;
    char error[64];
    char gate_name[65];
    char gate_phone[33];
} dks_console_gate_assign_result_t;

bool dks_proto_build_console_auth_start(uint32_t id, char *out, size_t cap);
bool dks_proto_build_console_gate_assign(
    uint32_t id,
    const char *gate_phone,
    char *out,
    size_t cap);

bool dks_proto_parse_console_auth_challenge(
    const char *json,
    dks_console_auth_challenge_t *out);
bool dks_proto_parse_console_auth_result(
    const char *json,
    dks_console_auth_result_t *out);
bool dks_proto_parse_console_gate_assign_result(
    const char *json,
    dks_console_gate_assign_result_t *out);

#ifdef __cplusplus
}
#endif

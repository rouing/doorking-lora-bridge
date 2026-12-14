#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "dks_cfg_validate.h"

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

#ifdef __cplusplus
}
#endif

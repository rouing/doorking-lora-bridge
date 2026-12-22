#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *device_id;
    const char *firmware;
    const char *board_variant;  /* "p4-eth" | "p4-wifi6" | "p4-nano" */
    const char *chip_rev;       /* e.g. "3.0" */
    const char *key_source;     /* "ecdsa_efuse" | "nvs_sw" */
    bool configured;
    bool linked;
    bool sec2_required;
    bool identifying;
    const char *ble_reason;     /* "unlinked" | "offline" | "manual" | NULL */
    const char *claim_code;     /* included ONLY when !linked && non-empty */
    bool wireless_enabled;
    int ext_led_gpio;           /* >= 0 -> "identify_led" */
    int ext_btn_gpio;           /* >= 0 -> "boot_button" */
    const char *net_link;       /* "ethernet" | "wifi" | "none" */
    bool eth_use_static;
    const char *hostname;
    const char *server_host;
    const char *server_stage;   /* "no_network"|"dns"|"tls"|"upgrade"|"auth"|"connected" */
    const char *server_state;   /* "pending"|"unassigned"|"assigned"|"unknown" */
    bool serial_ready;
} dks_info_params_t;

cJSON *dks_info_build_json(const dks_info_params_t *p);
bool dks_info_format_json(const dks_info_params_t *p, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif

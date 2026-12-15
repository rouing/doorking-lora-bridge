#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "dks_at_profile.h"
#include "dks_e220.h"
#include "dks_ota_policy.h"
#include "dks_sec2_session.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_ADMIN_MAX_BYTES         4096U
#define DKS_ADMIN_MAX_RADIO_CMDS    8U
#define DKS_ADMIN_MAX_RADIO_CMD_LEN 48U
#define DKS_ADMIN_MAX_LOGS_LEN      2048U
#define DKS_ADMIN_SERVER_URL_MAX    192U
#define DKS_ADMIN_SEC2_TTL_DEFAULT  300U
#define DKS_ADMIN_SEC2_TTL_MIN      30U
#define DKS_ADMIN_SEC2_TTL_MAX      600U
#define DKS_ADMIN_LOG_TAG_MAX       31U
#define DKS_ADMIN_COREDUMP_CHUNK    2048U
#define DKS_ADMIN_RTC_EPOCH_MIN     1700000000LL
#define DKS_ADMIN_RTC_EPOCH_MAX     4102444800LL
#define DKS_ADMIN_TZ_MAX            63U
#define DKS_ADMIN_HOST_MAX          64U

typedef enum {
    DKS_ADMIN_OP_NONE = 0,
    DKS_ADMIN_OP_STATUS_GET,
    DKS_ADMIN_OP_CONFIG_GET,
    DKS_ADMIN_OP_CONFIG_SET,
    DKS_ADMIN_OP_RADIO_AT,
    DKS_ADMIN_OP_RADIO_RECOVER,
    DKS_ADMIN_OP_RESTART,
    DKS_ADMIN_OP_LOGS_GET,
    DKS_ADMIN_OP_LOCAL_AUTH_GRANT,
    DKS_ADMIN_OP_LOCAL_USER_SET,
    DKS_ADMIN_OP_OTA_START,
    DKS_ADMIN_OP_OTA_STATUS,
    DKS_ADMIN_OP_OTA_ABORT,
    DKS_ADMIN_OP_E220_READ,
    DKS_ADMIN_OP_E220_WRITE,
    DKS_ADMIN_OP_BLE_SET,
    DKS_ADMIN_OP_RTC_GET,
    DKS_ADMIN_OP_RTC_SET,
    DKS_ADMIN_OP_LOGLEVEL_SET,
    DKS_ADMIN_OP_COREDUMP_GET,
} dks_admin_op_t;

typedef struct {
    int32_t id;
    dks_admin_op_t op;

    /* config_set fields */
    bool has_hostname;
    char hostname[33];
    bool has_eth_use_static;
    bool eth_use_static;
    bool has_eth_ip;
    char eth_ip[16];
    bool has_eth_netmask;
    char eth_netmask[16];
    bool has_eth_gateway;
    char eth_gateway[16];
    bool has_eth_dns;
    char eth_dns[16];
    bool has_server_url;
    char server_url[DKS_ADMIN_SERVER_URL_MAX];
    bool has_mdns_enabled;
    bool mdns_enabled;
    bool has_mdns_hostname;
    char mdns_hostname[33];
    bool has_dns_primary;
    char dns_primary[16];
    bool has_dns_backup;
    char dns_backup[16];
    bool has_eth_phy_mode;
    uint8_t eth_phy_mode;
    bool has_watchdog_enabled;
    bool watchdog_enabled;
    bool has_watchdog_timeout_s;
    uint32_t watchdog_timeout_s;
    bool has_ntp_enabled;
    bool ntp_enabled;
    bool has_ntp_server;
    char ntp_server[DKS_ADMIN_HOST_MAX + 1U];
    bool has_timezone;
    char timezone[DKS_ADMIN_TZ_MAX + 1U];
    bool has_syslog_enabled;
    bool syslog_enabled;
    bool has_syslog_host;
    char syslog_host[DKS_ADMIN_HOST_MAX + 1U];
    bool has_syslog_port;
    uint16_t syslog_port;

    /* ble_set */
    bool ble_enabled;

    /* rtc_set */
    int64_t rtc_epoch;

    /* loglevel_set (level: none|error|warn|info|debug|verbose) */
    char log_tag[DKS_ADMIN_LOG_TAG_MAX + 1U];
    char log_level[8];

    /* coredump_get */
    uint32_t cd_offset;
    uint32_t cd_max_bytes;
    bool cd_erase;

    /* radio_at fields */
    size_t cmd_count;
    char cmds[DKS_ADMIN_MAX_RADIO_CMDS][DKS_ADMIN_MAX_RADIO_CMD_LEN + 1U];

    /* logs_get fields */
    uint32_t since;
    uint16_t max;

    /* local_auth_grant / local_user_set fields */
    char grant_id[DKS_SEC2_GRANT_ID_MAX];
    char username[DKS_SEC2_USERNAME_MAX];
    uint8_t sec2_salt[DKS_SEC2_SALT_LEN];
    uint8_t sec2_verifier[DKS_SEC2_VERIFIER_LEN];
    uint32_t ttl_s;
    uint32_t generation;

    /* e220_write fields (key is a secret: never log or echo) */
    dks_e220_cfg_t e220;
    bool e220_preserve_key;

    /* ota_start / ota_abort fields */
    bool has_ota_release_id;
    char ota_release_id[DKS_OTA_RELEASE_ID_MAX];
    char ota_version[DKS_OTA_VERSION_MAX];
    char ota_board_variant[DKS_OTA_BOARD_VARIANT_MAX];
    char ota_sha256[DKS_OTA_SHA256_HEX_LEN + 1U];
    uint32_t ota_size;
    char ota_token[DKS_OTA_TOKEN_MAX];
    bool has_pq_sig;
    char ota_pq_alg[DKS_OTA_PQ_ALG_MAX];
    char ota_pq_key_id[DKS_OTA_PQ_KEY_ID_MAX];
    char ota_pq_sig_b64[DKS_OTA_PQ_SIG_B64_MAX];
} dks_admin_req_t;

typedef struct {
    char code[32];
    char field[32];
    int index; /* -1 when unused */
} dks_admin_parse_err_t;

/* Parse and validate an incoming RC-1 admin JSON request using the default AT profile. */
bool dks_admin_parse_request(
    const char *json,
    size_t len,
    dks_admin_req_t *out,
    dks_admin_parse_err_t *err);

/* Parse and validate an incoming RC-1 admin JSON request with an explicit AT profile. */
bool dks_admin_parse_request_with_profile(
    const char *json,
    size_t len,
    const dks_at_profile_t *profile,
    dks_admin_req_t *out,
    dks_admin_parse_err_t *err);

/* True for ops that require no active serial session (RC-5). */
bool dks_admin_op_requires_no_session(dks_admin_op_t op);

/* Build an admin_result error JSON frame <= 4,096 bytes. */
bool dks_admin_build_error(
    int32_t id,
    const char *error,
    const char *field,
    int index,
    char *out,
    size_t out_cap);

/*
 * Serialize `root` into `out` (capped at min(out_cap, DKS_ADMIN_MAX_BYTES + 1)),
 * trimming "text" or "results"[*]."reply" strings cleanly so the output NEVER
 * exceeds DKS_ADMIN_MAX_BYTES (4,096 bytes).
 */
bool dks_admin_serialize_trimmed(cJSON *root, char *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

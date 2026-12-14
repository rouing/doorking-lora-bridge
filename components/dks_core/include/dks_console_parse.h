#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "dks_at_grammar.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_CONSOLE_LINE_MAX 256

typedef enum {
    DKS_CMD_EMPTY = 0,
    DKS_CMD_NDJSON,
    DKS_CMD_LINE_TOO_LONG,
    DKS_CMD_UNKNOWN,
    DKS_CMD_INVALID_ARGS,
    DKS_CMD_HELP,
    DKS_CMD_ID,
    DKS_CMD_CLAIM_CODE,
    DKS_CMD_STATUS,
    DKS_CMD_NET_SHOW,
    DKS_CMD_NET_DHCP,
    DKS_CMD_NET_STATIC,
    DKS_CMD_NET_HOSTNAME,
    DKS_CMD_NET_MDNS_HOSTNAME,
    DKS_CMD_NET_MDNS_ENABLE,
    DKS_CMD_NET_MDNS_DISABLE,
    DKS_CMD_WIFI_SHOW,
    DKS_CMD_WIFI_OFF,
    DKS_CMD_WIFI_SETUP,
    DKS_CMD_BLE_START,
    DKS_CMD_BLE_STOP,
    DKS_CMD_SERVER_SHOW,
    DKS_CMD_SERVER_SET,
    DKS_CMD_SERVER_CLEAR,
    DKS_CMD_RADIO_SHOW,
    DKS_CMD_RADIO_AT,
    DKS_CMD_RADIO_RECOVER,
    DKS_CMD_RESTART,
    DKS_CMD_RESET_SETTINGS,
    DKS_CMD_FACTORY_RESET,
    DKS_CMD_LOG_ON,
    DKS_CMD_LOG_OFF,
    DKS_CMD_LOGIN,
    DKS_CMD_NTP_STATUS,
    DKS_CMD_NTP_SERVER,
    DKS_CMD_NTP_ENABLE,
    DKS_CMD_NTP_DISABLE,
    DKS_CMD_NTP_SYNC,
    DKS_CMD_NTP_TZ,
} dks_console_cmd_kind_t;

typedef struct {
    dks_console_cmd_kind_t kind;
    union {
        struct {
            char ip[32];
            char mask[32];
            char gw[32];
            char dns[32];
            bool has_gw;
            bool has_dns;
        } net_static;
        struct {
            char hostname[64];
        } net_hostname;
        struct {
            char hostname[64];
        } net_mdns_hostname;
        struct {
            char url[DKS_CONSOLE_LINE_MAX + 1];
        } server_set;
        struct {
            char cmds[DKS_AT_MAX_CMDS][DKS_AT_CMD_MAX_LEN + 1];
            size_t count;
        } radio_at;
        struct {
            bool yes;
        } reset;
        char ntp_server[65];
        char ntp_tz[65];
    } args;
} dks_console_cmd_t;

/**
 * Parse a console input line (case-insensitive command keywords).
 * - Lines > 256 chars -> DKS_CMD_LINE_TOO_LONG.
 * - Empty/whitespace-only -> DKS_CMD_EMPTY.
 * - First non-whitespace '{' -> DKS_CMD_NDJSON.
 * - Wireless commands (wifi, wifi off, wifi setup, ble start, ble stop) return DKS_CMD_UNKNOWN
 *   when wireless_enabled is false.
 */
dks_console_cmd_kind_t dks_console_parse(
    const char *line,
    bool wireless_enabled,
    dks_console_cmd_t *out);

#ifdef __cplusplus
}
#endif

#include "dks_console_parse.h"
#include <ctype.h>
#include <string.h>

static bool ascii_eq_ci(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool copy_str(char *dst, size_t dst_size, const char *src)
{
    size_t len = strlen(src);
    if (len >= dst_size) {
        return false;
    }
    memcpy(dst, src, len + 1U);
    return true;
}

dks_console_cmd_kind_t dks_console_parse(
    const char *line,
    bool wireless_enabled,
    dks_console_cmd_t *out)
{
    dks_console_cmd_t local;
    memset(&local, 0, sizeof(local));

    if (line == NULL) {
        local.kind = DKS_CMD_EMPTY;
        if (out != NULL) {
            *out = local;
        }
        return local.kind;
    }

    size_t raw_len = strlen(line);
    while (raw_len > 0U && (line[raw_len - 1U] == '\r' || line[raw_len - 1U] == '\n')) {
        raw_len--;
    }
    if (raw_len > DKS_CONSOLE_LINE_MAX) {
        local.kind = DKS_CMD_LINE_TOO_LONG;
        if (out != NULL) {
            *out = local;
        }
        return local.kind;
    }

    char buf[DKS_CONSOLE_LINE_MAX + 1];
    memcpy(buf, line, raw_len);
    buf[raw_len] = '\0';

    char *p = buf;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p == '\0') {
        local.kind = DKS_CMD_EMPTY;
        if (out != NULL) {
            *out = local;
        }
        return local.kind;
    }
    if (*p == '{') {
        local.kind = DKS_CMD_NDJSON;
        if (out != NULL) {
            *out = local;
        }
        return local.kind;
    }

    char *toks[12];
    size_t ntok = 0U;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        if (ntok >= 12U) {
            local.kind = DKS_CMD_INVALID_ARGS;
            if (out != NULL) {
                *out = local;
            }
            return local.kind;
        }
        toks[ntok++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t') {
            p++;
        }
        if (*p != '\0') {
            *p = '\0';
            p++;
        }
    }

    const char *cmd = toks[0];
    if (ascii_eq_ci(cmd, "help") || strcmp(cmd, "?") == 0) {
        local.kind = (ntok == 1U) ? DKS_CMD_HELP : DKS_CMD_INVALID_ARGS;
    } else if (ascii_eq_ci(cmd, "id")) {
        local.kind = (ntok == 1U) ? DKS_CMD_ID : DKS_CMD_INVALID_ARGS;
    } else if (ascii_eq_ci(cmd, "claim-code")) {
        local.kind = (ntok == 1U) ? DKS_CMD_CLAIM_CODE : DKS_CMD_INVALID_ARGS;
    } else if (ascii_eq_ci(cmd, "status")) {
        local.kind = (ntok == 1U) ? DKS_CMD_STATUS : DKS_CMD_INVALID_ARGS;
    } else if (ascii_eq_ci(cmd, "restart")) {
        local.kind = (ntok == 1U) ? DKS_CMD_RESTART : DKS_CMD_INVALID_ARGS;
    } else if (ascii_eq_ci(cmd, "net")) {
        if (ntok == 1U) {
            local.kind = DKS_CMD_NET_SHOW;
        } else if (ascii_eq_ci(toks[1], "dhcp")) {
            local.kind = (ntok == 2U) ? DKS_CMD_NET_DHCP : DKS_CMD_INVALID_ARGS;
        } else if (ascii_eq_ci(toks[1], "static")) {
            if (ntok >= 4U && ntok <= 6U &&
                copy_str(local.args.net_static.ip, sizeof(local.args.net_static.ip), toks[2]) &&
                copy_str(local.args.net_static.mask, sizeof(local.args.net_static.mask), toks[3])) {
                local.kind = DKS_CMD_NET_STATIC;
                if (ntok >= 5U) {
                    if (!copy_str(local.args.net_static.gw, sizeof(local.args.net_static.gw), toks[4])) {
                        local.kind = DKS_CMD_INVALID_ARGS;
                    } else {
                        local.args.net_static.has_gw = true;
                    }
                }
                if (local.kind == DKS_CMD_NET_STATIC && ntok == 6U) {
                    if (!copy_str(local.args.net_static.dns, sizeof(local.args.net_static.dns), toks[5])) {
                        local.kind = DKS_CMD_INVALID_ARGS;
                    } else {
                        local.args.net_static.has_dns = true;
                    }
                }
            } else {
                local.kind = DKS_CMD_INVALID_ARGS;
            }
        } else if (ascii_eq_ci(toks[1], "hostname")) {
            if (ntok == 2U) {
                local.args.net_hostname.hostname[0] = '\0';
                local.kind = DKS_CMD_NET_HOSTNAME;
            } else if (ntok == 3U &&
                copy_str(local.args.net_hostname.hostname, sizeof(local.args.net_hostname.hostname), toks[2])) {
                local.kind = DKS_CMD_NET_HOSTNAME;
            } else {
                local.kind = DKS_CMD_INVALID_ARGS;
            }
        } else if (ascii_eq_ci(toks[1], "mdns")) {
            if (ntok >= 3U && ascii_eq_ci(toks[2], "hostname")) {
                if (ntok == 3U) {
                    local.args.net_mdns_hostname.hostname[0] = '\0';
                    local.kind = DKS_CMD_NET_MDNS_HOSTNAME;
                } else if (ntok == 4U &&
                    copy_str(local.args.net_mdns_hostname.hostname,
                             sizeof(local.args.net_mdns_hostname.hostname),
                             toks[3])) {
                    local.kind = DKS_CMD_NET_MDNS_HOSTNAME;
                } else {
                    local.kind = DKS_CMD_INVALID_ARGS;
                }
            } else if (ntok == 3U && ascii_eq_ci(toks[2], "enable")) {
                local.kind = DKS_CMD_NET_MDNS_ENABLE;
            } else if (ntok == 3U && ascii_eq_ci(toks[2], "disable")) {
                local.kind = DKS_CMD_NET_MDNS_DISABLE;
            } else {
                local.kind = DKS_CMD_INVALID_ARGS;
            }
        } else {
            local.kind = DKS_CMD_INVALID_ARGS;
        }
    } else if (ascii_eq_ci(cmd, "wifi")) {
        if (!wireless_enabled) {
            local.kind = DKS_CMD_UNKNOWN;
        } else if (ntok == 1U) {
            local.kind = DKS_CMD_WIFI_SHOW;
        } else if (ntok == 2U && ascii_eq_ci(toks[1], "off")) {
            local.kind = DKS_CMD_WIFI_OFF;
        } else if (ntok == 2U && ascii_eq_ci(toks[1], "setup")) {
            local.kind = DKS_CMD_WIFI_SETUP;
        } else {
            local.kind = DKS_CMD_INVALID_ARGS;
        }
    } else if (ascii_eq_ci(cmd, "ble")) {
        if (!wireless_enabled) {
            local.kind = DKS_CMD_UNKNOWN;
        } else if (ntok == 2U && ascii_eq_ci(toks[1], "start")) {
            local.kind = DKS_CMD_BLE_START;
        } else if (ntok == 2U && ascii_eq_ci(toks[1], "stop")) {
            local.kind = DKS_CMD_BLE_STOP;
        } else {
            local.kind = DKS_CMD_INVALID_ARGS;
        }
    } else if (ascii_eq_ci(cmd, "server")) {
        if (ntok == 1U) {
            local.kind = DKS_CMD_SERVER_SHOW;
        } else if (ascii_eq_ci(toks[1], "set")) {
            if (ntok == 3U &&
                copy_str(local.args.server_set.url, sizeof(local.args.server_set.url), toks[2])) {
                local.kind = DKS_CMD_SERVER_SET;
            } else {
                local.kind = DKS_CMD_INVALID_ARGS;
            }
        } else if (ascii_eq_ci(toks[1], "clear")) {
            local.kind = (ntok == 2U) ? DKS_CMD_SERVER_CLEAR : DKS_CMD_INVALID_ARGS;
        } else {
            local.kind = DKS_CMD_INVALID_ARGS;
        }
    } else if (ascii_eq_ci(cmd, "radio")) {
        if (ntok == 1U) {
            local.kind = DKS_CMD_RADIO_SHOW;
        } else if (ascii_eq_ci(toks[1], "recover")) {
            local.kind = (ntok == 2U) ? DKS_CMD_RADIO_RECOVER : DKS_CMD_INVALID_ARGS;
        } else if (ascii_eq_ci(toks[1], "at")) {
            size_t cnt = ntok - 2U;
            if (cnt >= 1U && cnt <= DKS_AT_MAX_CMDS) {
                local.kind = DKS_CMD_RADIO_AT;
                local.args.radio_at.count = cnt;
                for (size_t i = 0; i < cnt; i++) {
                    if (!copy_str(local.args.radio_at.cmds[i], sizeof(local.args.radio_at.cmds[i]), toks[2U + i])) {
                        local.kind = DKS_CMD_INVALID_ARGS;
                        break;
                    }
                }
            } else {
                local.kind = DKS_CMD_INVALID_ARGS;
            }
        } else {
            local.kind = DKS_CMD_INVALID_ARGS;
        }
    } else if (ascii_eq_ci(cmd, "reset-settings")) {
        if (ntok == 1U) {
            local.kind = DKS_CMD_RESET_SETTINGS;
        } else if (ntok == 2U && ascii_eq_ci(toks[1], "--yes")) {
            local.kind = DKS_CMD_RESET_SETTINGS;
            local.args.reset.yes = true;
        } else {
            local.kind = DKS_CMD_INVALID_ARGS;
        }
    } else if (ascii_eq_ci(cmd, "factory-reset")) {
        if (ntok == 1U) {
            local.kind = DKS_CMD_FACTORY_RESET;
        } else if (ntok == 2U && ascii_eq_ci(toks[1], "--yes")) {
            local.kind = DKS_CMD_FACTORY_RESET;
            local.args.reset.yes = true;
        } else {
            local.kind = DKS_CMD_INVALID_ARGS;
        }
    } else if (ascii_eq_ci(cmd, "log")) {
        if (ntok == 2U && ascii_eq_ci(toks[1], "on")) {
            local.kind = DKS_CMD_LOG_ON;
        } else if (ntok == 2U && ascii_eq_ci(toks[1], "off")) {
            local.kind = DKS_CMD_LOG_OFF;
        } else {
            local.kind = DKS_CMD_INVALID_ARGS;
        }
    } else if (ascii_eq_ci(cmd, "login")) {
        local.kind = (ntok == 1U) ? DKS_CMD_LOGIN : DKS_CMD_INVALID_ARGS;
    } else if (ascii_eq_ci(cmd, "ntp")) {
        if (ntok == 1U) {
            local.kind = DKS_CMD_NTP_STATUS;
        } else if (ascii_eq_ci(toks[1], "status")) {
            local.kind = (ntok == 2U) ? DKS_CMD_NTP_STATUS : DKS_CMD_INVALID_ARGS;
        } else if (ascii_eq_ci(toks[1], "clear")) {
            if (ntok == 2U) {
                local.args.ntp_server[0] = '\0';
                local.kind = DKS_CMD_NTP_SERVER;
            } else {
                local.kind = DKS_CMD_INVALID_ARGS;
            }
        } else if (ascii_eq_ci(toks[1], "server") || ascii_eq_ci(toks[1], "set")) {
            if (ntok == 3U) {
                if (ascii_eq_ci(toks[1], "server") && ascii_eq_ci(toks[2], "default")) {
                    local.args.ntp_server[0] = '\0';
                    local.kind = DKS_CMD_NTP_SERVER;
                } else if (copy_str(local.args.ntp_server, sizeof(local.args.ntp_server), toks[2])) {
                    local.kind = DKS_CMD_NTP_SERVER;
                } else {
                    local.kind = DKS_CMD_INVALID_ARGS;
                }
            } else {
                local.kind = DKS_CMD_INVALID_ARGS;
            }
        } else if (ascii_eq_ci(toks[1], "enable")) {
            local.kind = (ntok == 2U) ? DKS_CMD_NTP_ENABLE : DKS_CMD_INVALID_ARGS;
        } else if (ascii_eq_ci(toks[1], "disable")) {
            local.kind = (ntok == 2U) ? DKS_CMD_NTP_DISABLE : DKS_CMD_INVALID_ARGS;
        } else if (ascii_eq_ci(toks[1], "sync")) {
            local.kind = (ntok == 2U) ? DKS_CMD_NTP_SYNC : DKS_CMD_INVALID_ARGS;
        } else if (ascii_eq_ci(toks[1], "tz")) {
            if (ntok == 2U) {
                local.args.ntp_tz[0] = '\0';
                local.kind = DKS_CMD_NTP_TZ;
            } else if (ntok == 3U &&
                       copy_str(local.args.ntp_tz, sizeof(local.args.ntp_tz), toks[2])) {
                local.kind = DKS_CMD_NTP_TZ;
            } else {
                local.kind = DKS_CMD_INVALID_ARGS;
            }
        } else {
            local.kind = DKS_CMD_INVALID_ARGS;
        }
    } else {
        local.kind = DKS_CMD_UNKNOWN;
    }

    if (out != NULL) {
        *out = local;
    }
    return local.kind;
}

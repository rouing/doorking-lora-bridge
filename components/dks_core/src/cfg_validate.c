#include "dks_cfg_validate.h"

#include <stddef.h>
#include <string.h>
#include "dks_url_host.h"

bool dks_ipv4_parse(const char *str, uint8_t out[4])
{
    if (!str || str[0] == '\0') {
        return false;
    }

    uint8_t octets[4] = { 0, 0, 0, 0 };
    const char *p = str;

    for (uint8_t idx = 0; idx < 4U; idx++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        /* Reject leading zeros such as "01" or "00", while allowing "0". */
        if (*p == '0' && p[1] >= '0' && p[1] <= '9') {
            return false;
        }

        uint32_t val = 0;
        uint8_t digits = 0;
        while (*p >= '0' && *p <= '9') {
            if (digits >= 3U) {
                return false;
            }
            val = val * 10U + (uint32_t)(*p - '0');
            digits++;
            p++;
        }
        if (val > 255U) {
            return false;
        }
        octets[idx] = (uint8_t)val;

        if (idx < 3U) {
            if (*p != '.') {
                return false;
            }
            p++;
        }
    }

    if (*p != '\0') {
        return false;
    }

    if (out) {
        memcpy(out, octets, sizeof(octets));
    }
    return true;
}

static bool is_valid_hostname(const char *hostname)
{
    if (!hostname || hostname[0] == '\0') {
        return false;
    }
    size_t len = strlen(hostname);
    if (len > 32U) {
        return false;
    }
    if (hostname[0] == '-' || hostname[len - 1] == '-') {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)hostname[i];
        bool ok = (c >= 'a' && c <= 'z') ||
                  (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') ||
                  (c == '-');
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool dks_cfg_validate(const dks_cfg_fields_t *cfg)
{
    if (!cfg) {
        return false;
    }
    if (!is_valid_hostname(cfg->hostname)) {
        return false;
    }

    if (cfg->eth_use_static) {
        if (!dks_ipv4_parse(cfg->eth_ip, NULL) || !dks_ipv4_parse(cfg->eth_netmask, NULL)) {
            return false;
        }
        if (cfg->eth_gateway && cfg->eth_gateway[0] != '\0' &&
            !dks_ipv4_parse(cfg->eth_gateway, NULL)) {
            return false;
        }
        if (cfg->eth_dns && cfg->eth_dns[0] != '\0' &&
            !dks_ipv4_parse(cfg->eth_dns, NULL)) {
            return false;
        }
    }

    if (cfg->server_url && cfg->server_url[0] != '\0') {
        if (!dks_url_is_valid_wss(cfg->server_url)) {
            return false;
        }
    }

    /* UD-F4 = A: fixed 19200 8N1 only */
    if (cfg->baud_rate != DKS_FIXED_BAUD_RATE ||
        cfg->data_bits != DKS_FIXED_DATA_BITS ||
        cfg->parity != DKS_FIXED_PARITY ||
        cfg->stop_bits != DKS_FIXED_STOP_BITS) {
        return false;
    }

    return true;
}

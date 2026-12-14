#include "dks_url_host.h"

#include <ctype.h>
#include <string.h>

static bool is_valid_host_label_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') ||
           c == '-' || c == '.';
}

bool dks_url_parse_wss(const char *url, dks_wss_url_t *out)
{
    if (!url || strncmp(url, "wss://", 6) != 0) {
        return false;
    }

    for (const char *p = url; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20U || c == 0x7FU) {
            return false;
        }
        if (c == '?' || c == '#') {
            return false;
        }
    }

    const char *authority = url + 6;
    const char *path = strchr(authority, '/');
    if (!path || strcmp(path, "/api/bridge/v1") != 0) {
        return false;
    }

    const char *auth_end = path;
    if (auth_end == authority) {
        return false;
    }

    const char *colon = NULL;
    for (const char *p = authority; p < auth_end; p++) {
        if (*p == '@') {
            return false;
        }
        if (*p == ':') {
            if (colon != NULL) {
                return false;
            }
            colon = p;
        }
    }

    const char *host_end = colon ? colon : auth_end;
    size_t host_len = (size_t)(host_end - authority);
    if (host_len == 0 || host_len >= DKS_URL_HOST_MAX) {
        return false;
    }

    /* Strip a single trailing FQDN dot (e.g. "bridge.example.test.") */
    if (host_len > 1 && authority[host_len - 1] == '.') {
        host_len--;
    }

    if (authority[0] == '.' || authority[0] == '-' ||
        authority[host_len - 1] == '.' || authority[host_len - 1] == '-') {
        return false;
    }

    for (size_t i = 0; i < host_len; i++) {
        unsigned char c = (unsigned char)authority[i];
        if (!is_valid_host_label_char(c)) {
            return false;
        }
        if (c == '.' && i > 0 && authority[i - 1] == '.') {
            return false;
        }
    }

    uint16_t port = 443U;
    bool has_port = false;
    if (colon != NULL) {
        const char *port_str = colon + 1;
        size_t port_len = (size_t)(auth_end - port_str);
        if (port_len == 0 || port_len > 5) {
            return false;
        }
        uint32_t port_val = 0;
        for (size_t i = 0; i < port_len; i++) {
            unsigned char c = (unsigned char)port_str[i];
            if (c < '0' || c > '9') {
                return false;
            }
            port_val = port_val * 10U + (uint32_t)(c - '0');
        }
        /* DC-1: port 443 only, no leading zeros */
        if (port_val != 443U || port_len != 3U) {
            return false;
        }
        port = 443U;
        has_port = true;
    }

    if (out) {
        for (size_t i = 0; i < host_len; i++) {
            out->host[i] = (char)tolower((unsigned char)authority[i]);
        }
        out->host[host_len] = '\0';
        out->port = port;
        out->has_port = has_port;
    }

    return true;
}

bool dks_url_is_valid_wss(const char *url)
{
    return dks_url_parse_wss(url, NULL);
}

bool dks_url_signed_host(const char *url, char *out, size_t out_size)
{
    if (!out || out_size < 2) {
        return false;
    }
    dks_wss_url_t parsed;
    if (!dks_url_parse_wss(url, &parsed)) {
        return false;
    }
    size_t len = strlen(parsed.host);
    if (len >= out_size) {
        return false;
    }
    memcpy(out, parsed.host, len + 1);
    return true;
}

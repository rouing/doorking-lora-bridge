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

static bool parse_authority(const char *authority, const char *auth_end, dks_wss_url_t *out)
{
    const char *colon = memchr(authority, ':', (size_t)(auth_end - authority));
    if (colon && (auth_end - colon != 4 || memcmp(colon, ":443", 4) != 0)) {
        return false;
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

    if (out) {
        for (size_t i = 0; i < host_len; i++) {
            out->host[i] = (char)tolower((unsigned char)authority[i]);
        }
        out->host[host_len] = '\0';
        out->port = 443U;
        out->has_port = colon != NULL;
    }

    return true;
}

bool dks_url_parse_host(const char *authority, dks_wss_url_t *out)
{
    return authority && parse_authority(authority, authority + strlen(authority), out);
}

bool dks_url_parse_wss(const char *url, dks_wss_url_t *out)
{
    if (!url || strncmp(url, "wss://", 6) != 0) {
        return false;
    }
    const char *authority = url + 6;
    const char *path = strchr(authority, '/');
    return path && strcmp(path, BRIDGE_DEFAULT_PATH) == 0 &&
           parse_authority(authority, path, out);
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

#include "dks_http_check.h"

#include <ctype.h>
#include <string.h>

static bool ascii_ieq(const char *a, const char *b, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (tolower(ca) != tolower(cb)) {
            return false;
        }
    }
    return true;
}

static bool has_forbidden_host_chars(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c <= 0x20U || c >= 0x7FU || c == '@' || c == '/' || c == '?' || c == '#') {
            return true;
        }
    }
    return false;
}

bool dks_http_check_host(const char *host_hdr,
                         const char *current_ip,
                         const char *hostname,
                         char *bare_host_out,
                         size_t bare_host_size)
{
    if (bare_host_out && bare_host_size > 0U) {
        bare_host_out[0] = '\0';
    }
    if (!host_hdr || host_hdr[0] == '\0') {
        return false;
    }

    size_t len = strlen(host_hdr);
    if (has_forbidden_host_chars(host_hdr, len)) {
        return false;
    }

    /* Strip optional :80; reject any other port or bare colon */
    const char *colon = strchr(host_hdr, ':');
    size_t bare_len = len;
    if (colon != NULL) {
        if (strcmp(colon, ":80") != 0) {
            return false;
        }
        bare_len = (size_t)(colon - host_hdr);
        if (bare_len == 0U) {
            return false;
        }
    }

    bool matched = false;
    if (current_ip != NULL && current_ip[0] != '\0') {
        size_t ip_len = strlen(current_ip);
        if (bare_len == ip_len && memcmp(host_hdr, current_ip, bare_len) == 0) {
            matched = true;
        }
    }

    if (!matched && hostname != NULL && hostname[0] != '\0') {
        size_t hn_len = strlen(hostname);
        static const char k_local[] = ".local";
        size_t local_len = sizeof(k_local) - 1U;
        if (bare_len == hn_len + local_len &&
            ascii_ieq(host_hdr, hostname, hn_len) &&
            ascii_ieq(host_hdr + hn_len, k_local, local_len)) {
            matched = true;
        }
    }

    if (!matched) {
        return false;
    }

    if (bare_host_out && bare_host_size > 0U) {
        if (bare_len + 1U > bare_host_size) {
            return false;
        }
        for (size_t i = 0; i < bare_len; i++) {
            bare_host_out[i] = (char)tolower((unsigned char)host_hdr[i]);
        }
        bare_host_out[bare_len] = '\0';
    }

    return true;
}

bool dks_http_check_origin(const char *origin_hdr, const char *bare_host)
{
    if (origin_hdr == NULL || origin_hdr[0] == '\0') {
        return true;
    }
    if (bare_host == NULL || bare_host[0] == '\0') {
        return false;
    }

    static const char k_http[] = "http://";
    size_t prefix_len = sizeof(k_http) - 1U;
    size_t orig_len = strlen(origin_hdr);
    size_t host_len = strlen(bare_host);

    if (orig_len < prefix_len + host_len) {
        return false;
    }
    if (!ascii_ieq(origin_hdr, k_http, prefix_len)) {
        return false;
    }
    if (!ascii_ieq(origin_hdr + prefix_len, bare_host, host_len)) {
        return false;
    }

    const char *tail = origin_hdr + prefix_len + host_len;
    if (tail[0] == '\0') {
        return true;
    }
    if (strcmp(tail, ":80") == 0) {
        return true;
    }
    return false;
}

bool dks_http_check_json_content_type(const char *ct_hdr)
{
    if (!ct_hdr || ct_hdr[0] == '\0') {
        return false;
    }
    static const char k_json[] = "application/json";
    size_t json_len = sizeof(k_json) - 1U;
    size_t ct_len = strlen(ct_hdr);
    if (ct_len < json_len || !ascii_ieq(ct_hdr, k_json, json_len)) {
        return false;
    }
    const char *p = ct_hdr + json_len;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return (*p == '\0' || *p == ';');
}

bool dks_http_check_bridge_header(const char *hdr)
{
    return hdr != NULL && strcmp(hdr, "1") == 0;
}

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_URL_HOST_MAX 128
#define DKS_URL_AUTHORITY_MAX (DKS_URL_HOST_MAX + sizeof(":443") - 1U)
#define BRIDGE_DEFAULT_PATH "/api/bridge/v1"

typedef struct {
    char host[DKS_URL_HOST_MAX];
    uint16_t port;
    bool has_port;
} dks_wss_url_t;

/* Validate a bare bridge host with optional :443, without scheme or path. */
bool dks_url_parse_host(const char *authority, dks_wss_url_t *out);

/*
 * Parse and validate a bridge server URL:
 *   - scheme must be "wss://"
 *   - no control characters, spaces, '@', '?', or '#'
 *   - non-empty host (< 128 bytes), lowercased in out->host
 *   - port omitted or explicitly 443
 *   - exact path "/api/bridge/v1"
 */
bool dks_url_parse_wss(const char *url, dks_wss_url_t *out);

bool dks_url_is_valid_wss(const char *url);

/* Write the canonical lowercase host without port for DC-5 auth signing. */
bool dks_url_signed_host(const char *url, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif

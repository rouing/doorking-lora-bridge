#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Validate HTTP Host header against current IPv4 literal or <hostname>.local
 * (optional :80 stripped, lower-cased into bare_host_out).
 */
bool dks_http_check_host(const char *host_hdr,
                         const char *current_ip,
                         const char *hostname,
                         char *bare_host_out,
                         size_t bare_host_size);

/**
 * Validate HTTP Origin header (AD-25 / PC-14).
 * Allowed ONLY when origin_hdr is NULL/empty OR case-insensitively matches
 * "http://<bare_host>" or "http://<bare_host>:80".
 */
bool dks_http_check_origin(const char *origin_hdr, const char *bare_host);

/**
 * Validate Content-Type header is "application/json" (optional ";..." params,
 * case-insensitive).
 */
bool dks_http_check_json_content_type(const char *ct_hdr);

/**
 * Validate X-DKS-Bridge header is exact "1".
 */
bool dks_http_check_bridge_header(const char *hdr);

#ifdef __cplusplus
}
#endif

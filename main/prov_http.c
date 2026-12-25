#include "prov_http.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config_store.h"
#include "cJSON.h"
#include "dks_http_check.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "eth_mgr.h"
#include "ota_mgr.h"
#include "prov_mgr.h"
#include "sec2_mgr.h"
#include "setup_page_csp.h"
#include "wifi_mgr.h"
#include "mbedtls/platform_util.h"

static const char *TAG = "prov_http";

#define PROV_HTTP_MAX_BODY_LEN 1024U
#define PROV_HTTP_SEC2_MAX_BODY_LEN 4096U
#define PROV_HTTP_RESP_BUF_SIZE 1024U

extern const uint8_t _binary_setup_page_html_start[];
extern const uint8_t _binary_setup_page_html_end[];

static httpd_handle_t s_server = NULL;

/* retry_after_s > 0 adds "retryAfter":N to the body (429/401 lockout/backoff replies). */
static esp_err_t send_json_error_retry(httpd_req_t *req, const char *status, const char *err_code,
                                       uint32_t retry_after_s)
{
    char buf[160];
    int n;
    if (retry_after_s > 0U) {
        n = snprintf(buf, sizeof(buf), "{\"ok\":false,\"error\":\"%s\",\"retryAfter\":%u}", err_code,
                     (unsigned)retry_after_s);
    } else {
        n = snprintf(buf, sizeof(buf), "{\"ok\":false,\"error\":\"%s\"}", err_code);
    }
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return ESP_FAIL;
    }
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, n);
}

static esp_err_t send_json_error(httpd_req_t *req, const char *status, const char *err_code)
{
    return send_json_error_retry(req, status, err_code, 0U);
}

/* Validate X-DKS-Bridge header; sends 403 and returns false on failure. */
static bool check_bridge_header_or_reply(httpd_req_t *req)
{
    char bridge_hdr[16] = {0};
    size_t bridge_len = httpd_req_get_hdr_value_len(req, "X-DKS-Bridge");
    if (bridge_len == 0 || bridge_len >= sizeof(bridge_hdr) ||
        httpd_req_get_hdr_value_str(req, "X-DKS-Bridge", bridge_hdr, sizeof(bridge_hdr)) != ESP_OK ||
        !dks_http_check_bridge_header(bridge_hdr)) {
        (void)send_json_error(req, "403 Forbidden", "missing_header");
        return false;
    }
    return true;
}

/* Read req->content_len bytes into buf (caller already checked <= cap). Sends 408/400 on failure. */
static esp_err_t recv_request_body(httpd_req_t *req, uint8_t *buf, size_t *out_len)
{
    size_t total_read = 0;
    uint8_t timeout_retries = 0;
    while (total_read < (size_t)req->content_len) {
        int r = httpd_req_recv(req, (char *)(buf + total_read), (size_t)req->content_len - total_read);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT) {
                timeout_retries++;
                if (timeout_retries > 3U) {
                    (void)send_json_error(req, "408 Request Timeout", "request_timeout");
                    return ESP_ERR_INVALID_STATE;
                }
                continue;
            }
            (void)send_json_error(req, "400 Bad Request", "bad_request");
            return ESP_ERR_INVALID_STATE;
        }
        timeout_retries = 0;
        total_read += (size_t)r;
    }
    *out_len = total_read;
    return ESP_OK;
}

static bool validate_host_and_origin(httpd_req_t *req)
{
    char host_hdr[128] = {0};
    size_t host_len = httpd_req_get_hdr_value_len(req, "Host");
    if (host_len == 0 || host_len >= sizeof(host_hdr) ||
        httpd_req_get_hdr_value_str(req, "Host", host_hdr, sizeof(host_hdr)) != ESP_OK) {
        (void)send_json_error(req, "403 Forbidden", "host_not_allowed");
        return false;
    }

    bridge_config_t cfg;
    eth_status_t eth;
    wifi_status_t wifi;
    config_store_get(&cfg);
    eth_mgr_get_status(&eth);
    wifi_mgr_get_status(&wifi);

    const char *hostname = NULL;
    if (cfg.mdns_enabled) {
        hostname = (cfg.mdns_hostname[0] != '\0')
                       ? cfg.mdns_hostname
                       : ((cfg.hostname[0] != '\0') ? cfg.hostname : CONFIG_DEFAULT_HOSTNAME);
    }
    char bare_host[128] = {0};

    bool ok = false;
    bool host_ok =
        dks_http_check_host(host_hdr, eth.has_ip ? eth.ip_str : NULL, hostname, bare_host, sizeof(bare_host));
    if (!host_ok && wifi.connected) {
        host_ok = dks_http_check_host(host_hdr, wifi.ip_str, hostname, bare_host, sizeof(bare_host));
    }
    if (!host_ok) {
        (void)send_json_error(req, "403 Forbidden", "host_not_allowed");
        goto out;
    }

    char origin_hdr[160] = {0};
    size_t origin_len = httpd_req_get_hdr_value_len(req, "Origin");
    if (origin_len > 0) {
        if (origin_len >= sizeof(origin_hdr) ||
            httpd_req_get_hdr_value_str(req, "Origin", origin_hdr, sizeof(origin_hdr)) != ESP_OK ||
            !dks_http_check_origin(origin_hdr, bare_host)) {
            (void)send_json_error(req, "403 Forbidden", "origin_not_allowed");
            goto out;
        }
    }

    ok = true;
out:
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return ok;
}

static esp_err_t handle_get_root(httpd_req_t *req)
{
    if (!validate_host_and_origin(req)) {
        return ESP_OK;
    }

    size_t html_len = (size_t)((uintptr_t)_binary_setup_page_html_end - (uintptr_t)_binary_setup_page_html_start);
    if (html_len > 0 && _binary_setup_page_html_start[html_len - 1] == '\0') {
        html_len--;
    }

    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(req, "Content-Security-Policy", DKS_SETUP_PAGE_CSP);
    return httpd_resp_send(req, (const char *)_binary_setup_page_html_start, (ssize_t)html_len);
}

static esp_err_t handle_get_info(httpd_req_t *req)
{
    if (!validate_host_and_origin(req)) {
        return ESP_OK;
    }

    char resp_buf[PROV_HTTP_RESP_BUF_SIZE];
    esp_err_t err = prov_mgr_build_info_json(resp_buf, sizeof(resp_buf), true);
    if (err != ESP_OK) {
        return send_json_error(req, "500 Internal Server Error", "info_build_failed");
    }

    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, resp_buf);
}

static esp_err_t handle_post_cmd(httpd_req_t *req)
{
    if (!validate_host_and_origin(req)) {
        return ESP_OK;
    }

    if (!check_bridge_header_or_reply(req)) {
        return ESP_OK;
    }

    char ct_hdr[96] = {0};
    size_t ct_len = httpd_req_get_hdr_value_len(req, "Content-Type");
    if (ct_len == 0 || ct_len >= sizeof(ct_hdr) ||
        httpd_req_get_hdr_value_str(req, "Content-Type", ct_hdr, sizeof(ct_hdr)) != ESP_OK ||
        !dks_http_check_json_content_type(ct_hdr)) {
        return send_json_error(req, "415 Unsupported Media Type", "unsupported_media_type");
    }

    if (req->content_len <= 0) {
        return send_json_error(req, "400 Bad Request", "invalid_json");
    }
    if ((size_t)req->content_len > PROV_HTTP_MAX_BODY_LEN) {
        return send_json_error(req, "413 Content Too Large", "request_too_large");
    }

    char body[PROV_HTTP_MAX_BODY_LEN + 1U];
    size_t total_read = 0;
    if (recv_request_body(req, (uint8_t *)body, &total_read) != ESP_OK) {
        mbedtls_platform_zeroize(body, sizeof(body));
        return ESP_OK;
    }
    body[total_read] = '\0';

    char resp_buf[PROV_HTTP_RESP_BUF_SIZE];
    esp_err_t err = prov_mgr_handle_json(DKS_CARRIER_LAN, body, resp_buf, sizeof(resp_buf));
    mbedtls_platform_zeroize(body, sizeof(body));
    if (err != ESP_OK) {
        return send_json_error(req, "500 Internal Server Error", "internal_error");
    }

    const char *http_status = "200 OK";
    cJSON *resp_json = cJSON_Parse(resp_buf);
    if (resp_json) {
        const cJSON *ok_item = cJSON_GetObjectItemCaseSensitive(resp_json, "ok");
        if (!cJSON_IsTrue(ok_item)) {
            const cJSON *err_item = cJSON_GetObjectItemCaseSensitive(resp_json, "error");
            const char *err_code = (cJSON_IsString(err_item) && err_item->valuestring) ? err_item->valuestring : "";
            if (strcmp(err_code, "session_open") == 0 || strcmp(err_code, "busy") == 0) {
                http_status = "409 Conflict";
            } else if (strcmp(err_code, "auth_required") == 0) {
                http_status = "401 Unauthorized";
            } else if (strcmp(err_code, "save_failed") == 0 || strcmp(err_code, "internal_error") == 0) {
                http_status = "500 Internal Server Error";
            } else {
                http_status = "400 Bad Request";
            }
        }
        cJSON_Delete(resp_json);
    }

    httpd_resp_set_status(req, http_status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, resp_buf);
}

static const char *http_status_line(uint16_t code)
{
    switch (code) {
    case 200:
        return "200 OK";
    case 400:
        return "400 Bad Request";
    case 401:
        return "401 Unauthorized";
    case 403:
        return "403 Forbidden";
    case 409:
        return "409 Conflict";
    case 413:
        return "413 Content Too Large";
    case 415:
        return "415 Unsupported Media Type";
    case 429:
        return "429 Too Many Requests";
    default:
        return "500 Internal Server Error";
    }
}

static bool check_octet_stream_content_type(const char *ct)
{
    if (!ct) {
        return false;
    }
    while (*ct == ' ' || *ct == '\t') {
        ct++;
    }
    static const char k_oct[] = "application/octet-stream";
    size_t klen = sizeof(k_oct) - 1U;
    if (strncasecmp(ct, k_oct, klen) != 0) {
        return false;
    }
    char next = ct[klen];
    return (next == '\0' || next == ';' || next == ' ' || next == '\t');
}

static void parse_session_cookie(httpd_req_t *req, bool *out_present, uint32_t *out_val)
{
    *out_present = false;
    *out_val = 0U;

    size_t clen = httpd_req_get_hdr_value_len(req, "Cookie");
    if (clen == 0U || clen >= 256U) {
        return;
    }
    char hdr[256];
    if (httpd_req_get_hdr_value_str(req, "Cookie", hdr, sizeof(hdr)) != ESP_OK) {
        return;
    }

    const char *p = hdr;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == ';') {
            p++;
        }
        if (strncmp(p, "session=", 8) == 0) {
            p += 8;
            if (*p >= '0' && *p <= '9') {
                uint64_t acc = 0;
                bool ok = true;
                while (*p != '\0' && *p != ';' && *p != ' ' && *p != '\t') {
                    if (*p < '0' || *p > '9') {
                        ok = false;
                        break;
                    }
                    acc = acc * 10ULL + (uint64_t)(*p - '0');
                    if (acc > UINT32_MAX) {
                        ok = false;
                        break;
                    }
                    p++;
                }
                if (ok && acc > 0ULL) {
                    *out_present = true;
                    *out_val = (uint32_t)acc;
                    return;
                }
            }
        }
        while (*p != '\0' && *p != ';') {
            p++;
        }
    }
}

static esp_err_t read_sec2_body(httpd_req_t *req, uint8_t *buf, size_t cap, size_t *out_len)
{
    if (!validate_host_and_origin(req)) {
        return ESP_ERR_INVALID_STATE;
    }

    if (!check_bridge_header_or_reply(req)) {
        return ESP_ERR_INVALID_STATE;
    }

    char ct_hdr[96] = {0};
    size_t ct_len = httpd_req_get_hdr_value_len(req, "Content-Type");
    if (ct_len == 0 || ct_len >= sizeof(ct_hdr) ||
        httpd_req_get_hdr_value_str(req, "Content-Type", ct_hdr, sizeof(ct_hdr)) != ESP_OK ||
        !check_octet_stream_content_type(ct_hdr)) {
        (void)send_json_error(req, "415 Unsupported Media Type", "unsupported_media_type");
        return ESP_ERR_INVALID_STATE;
    }

    if (req->content_len <= 0) {
        (void)send_json_error(req, "400 Bad Request", "bad_request");
        return ESP_ERR_INVALID_STATE;
    }
    if ((size_t)req->content_len > cap) {
        (void)send_json_error(req, "413 Content Too Large", "request_too_large");
        return ESP_ERR_INVALID_STATE;
    }

    return recv_request_body(req, buf, out_len);
}

static esp_err_t send_sec2_reply(httpd_req_t *req, const sec2_mgr_reply_t *rep)
{
    char cookie_hdr[96];
    if (rep->cookie_op == DKS_SEC2_COOKIE_SET) {
        snprintf(cookie_hdr, sizeof(cookie_hdr), "session=%u; Path=/api/prov/sec2; HttpOnly; SameSite=Strict",
                 (unsigned)rep->new_cookie);
        httpd_resp_set_hdr(req, "Set-Cookie", cookie_hdr);
    } else if (rep->cookie_op == DKS_SEC2_COOKIE_CLEAR) {
        httpd_resp_set_hdr(req, "Set-Cookie", "session=; Path=/api/prov/sec2; HttpOnly; SameSite=Strict; Max-Age=0");
    }

    char retry_hdr[16];
    if ((rep->http_status == 429 || rep->http_status == 401) && rep->retry_after_s > 0U) {
        snprintf(retry_hdr, sizeof(retry_hdr), "%u", (unsigned)rep->retry_after_s);
        httpd_resp_set_hdr(req, "Retry-After", retry_hdr);
    }

    if (rep->http_status == 200 && rep->outbuf && rep->outlen > 0U) {
        httpd_resp_set_status(req, "200 OK");
        httpd_resp_set_type(req, "application/octet-stream");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        return httpd_resp_send(req, (const char *)rep->outbuf, (ssize_t)rep->outlen);
    }

    const char *err_code = rep->error_code ? rep->error_code : "internal_error";
    const uint32_t retry_s = (rep->http_status == 429 || rep->http_status == 401) ? rep->retry_after_s : 0U;
    return send_json_error_retry(req, http_status_line(rep->http_status), err_code, retry_s);
}

static esp_err_t handle_post_sec2_session(httpd_req_t *req)
{
    uint8_t *body = (uint8_t *)malloc(PROV_HTTP_SEC2_MAX_BODY_LEN);
    if (!body) {
        return send_json_error(req, "500 Internal Server Error", "internal_error");
    }

    size_t body_len = 0;
    if (read_sec2_body(req, body, PROV_HTTP_SEC2_MAX_BODY_LEN, &body_len) != ESP_OK) {
        mbedtls_platform_zeroize(body, PROV_HTTP_SEC2_MAX_BODY_LEN);
        free(body);
        return ESP_OK;
    }

    dks_sec2_msg_type_t msg_type = sec2_mgr_classify_session_msg(body, body_len);
    if (msg_type == DKS_SEC2_MSG_INVALID) {
        mbedtls_platform_zeroize(body, PROV_HTTP_SEC2_MAX_BODY_LEN);
        free(body);
        return send_json_error(req, "400 Bad Request", "sec2_invalid_payload");
    }

    bool cookie_present = false;
    uint32_t cookie_val = 0U;
    parse_session_cookie(req, &cookie_present, &cookie_val);

    sec2_mgr_reply_t rep;
    sec2_mgr_handle_request(DKS_SEC2_TRANSPORT_LAN, cookie_present, cookie_val, msg_type, body, body_len, &rep);
    mbedtls_platform_zeroize(body, PROV_HTTP_SEC2_MAX_BODY_LEN);
    free(body);

    esp_err_t res = send_sec2_reply(req, &rep);
    free(rep.outbuf);
    return res;
}

static esp_err_t handle_post_sec2_cmd(httpd_req_t *req)
{
    uint8_t *body = (uint8_t *)malloc(PROV_HTTP_SEC2_MAX_BODY_LEN);
    if (!body) {
        return send_json_error(req, "500 Internal Server Error", "internal_error");
    }

    size_t body_len = 0;
    if (read_sec2_body(req, body, PROV_HTTP_SEC2_MAX_BODY_LEN, &body_len) != ESP_OK) {
        mbedtls_platform_zeroize(body, PROV_HTTP_SEC2_MAX_BODY_LEN);
        free(body);
        return ESP_OK;
    }

    bool cookie_present = false;
    uint32_t cookie_val = 0U;
    parse_session_cookie(req, &cookie_present, &cookie_val);

    sec2_mgr_reply_t rep;
    sec2_mgr_handle_request(DKS_SEC2_TRANSPORT_LAN, cookie_present, cookie_val, DKS_SEC2_MSG_APP_CMD, body, body_len,
                            &rep);
    mbedtls_platform_zeroize(body, PROV_HTTP_SEC2_MAX_BODY_LEN);
    free(body);

    esp_err_t res = send_sec2_reply(req, &rep);
    free(rep.outbuf);
    return res;
}

static esp_err_t json_err_handler(httpd_req_t *req, httpd_err_code_t err)
{
    switch (err) {
    case HTTPD_400_BAD_REQUEST:
        (void)send_json_error(req, "400 Bad Request", "bad_request");
        break;
    case HTTPD_404_NOT_FOUND:
        (void)send_json_error(req, "404 Not Found", "not_found");
        break;
    case HTTPD_405_METHOD_NOT_ALLOWED:
        (void)send_json_error(req, "405 Method Not Allowed", "method_not_allowed");
        break;
    case HTTPD_408_REQ_TIMEOUT:
        (void)send_json_error(req, "408 Request Timeout", "request_timeout");
        break;
    case HTTPD_411_LENGTH_REQUIRED:
        (void)send_json_error(req, "411 Length Required", "length_required");
        break;
    case HTTPD_413_CONTENT_TOO_LARGE:
        (void)send_json_error(req, "413 Content Too Large", "request_too_large");
        break;
    case HTTPD_414_URI_TOO_LONG:
        (void)send_json_error(req, "414 URI Too Long", "uri_too_long");
        break;
    case HTTPD_431_REQ_HDR_FIELDS_TOO_LARGE:
        (void)send_json_error(req, "431 Request Header Fields Too Large", "headers_too_large");
        break;
    case HTTPD_500_INTERNAL_SERVER_ERROR:
        (void)send_json_error(req, "500 Internal Server Error", "internal_error");
        break;
    case HTTPD_501_METHOD_NOT_IMPLEMENTED:
        (void)send_json_error(req, "501 Method Not Implemented", "not_implemented");
        break;
    case HTTPD_505_VERSION_NOT_SUPPORTED:
        (void)send_json_error(req, "505 HTTP Version Not Supported", "http_version_not_supported");
        break;
    default:
        (void)send_json_error(req, "500 Internal Server Error", "internal_error");
        break;
    }
    return ESP_FAIL;
}

#define PROV_HTTP_OTA_BUF_BYTES 4096U
#define PROV_HTTP_OTA_MAX_TIMEOUTS 12U                          /* 12 * 5 s = 60 s consecutive recv stall timeout */
#define PROV_HTTP_OTA_MAX_DURATION_US (300LL * 1000LL * 1000LL) /* 300 s total upload deadline */

/* Streaming LAN OTA. Auth: one-time upload token minted by the Security 2-gated ota_begin op. */
static esp_err_t handle_post_ota(httpd_req_t *req)
{
    if (!validate_host_and_origin(req)) {
        return ESP_OK;
    }

    char tok[OTA_MGR_LOCAL_TOKEN_HEX_LEN + 1U] = {0};
    size_t tok_len = httpd_req_get_hdr_value_len(req, "X-DKS-OTA-Token");
    if (tok_len != OTA_MGR_LOCAL_TOKEN_HEX_LEN ||
        httpd_req_get_hdr_value_str(req, "X-DKS-OTA-Token", tok, sizeof(tok)) != ESP_OK ||
        !ota_mgr_local_verify_token(tok)) {
        mbedtls_platform_zeroize(tok, sizeof(tok));
        return send_json_error(req, "401 Unauthorized", "unauthorized");
    }
    mbedtls_platform_zeroize(tok, sizeof(tok));

    uint8_t *buf = (uint8_t *)malloc(PROV_HTTP_OTA_BUF_BYTES);
    if (!buf) {
        ota_mgr_local_abort(DKS_OTA_LOCAL_TRANSPORT_LAN);
        return send_json_error(req, "500 Internal Server Error", "internal_error");
    }

    const bool wdt = (esp_task_wdt_status(NULL) == ESP_OK);
    const int64_t deadline_us = esp_timer_get_time() + PROV_HTTP_OTA_MAX_DURATION_US;
    char err[24] = {0};
    size_t offset = 0U;
    size_t remaining = req->content_len;
    unsigned timeouts = 0U;
    while (remaining > 0U) {
        if (wdt) {
            (void)esp_task_wdt_reset();
        }
        if (esp_timer_get_time() >= deadline_us) {
            free(buf);
            ota_mgr_local_abort(DKS_OTA_LOCAL_TRANSPORT_LAN);
            httpd_resp_set_hdr(req, "Connection", "close");
            (void)send_json_error(req, "408 Request Timeout", "request_timeout");
            return ESP_FAIL;
        }
        size_t want = remaining > PROV_HTTP_OTA_BUF_BYTES ? PROV_HTTP_OTA_BUF_BYTES : remaining;
        int r = httpd_req_recv(req, (char *)buf, want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts >= PROV_HTTP_OTA_MAX_TIMEOUTS) {
                free(buf);
                ota_mgr_local_abort(DKS_OTA_LOCAL_TRANSPORT_LAN);
                httpd_resp_set_hdr(req, "Connection", "close");
                (void)send_json_error(req, "408 Request Timeout", "request_timeout");
                return ESP_FAIL;
            }
            continue;
        }
        if (r <= 0) {
            free(buf);
            ota_mgr_local_abort(DKS_OTA_LOCAL_TRANSPORT_LAN);
            return ESP_FAIL; /* socket is dead; httpd closes it */
        }
        timeouts = 0U;
        size_t expected = 0U;
        if (ota_mgr_local_write(DKS_OTA_LOCAL_TRANSPORT_LAN, offset, buf, (size_t)r, &expected, err, sizeof(err)) !=
            ESP_OK) {
            free(buf);
            ota_mgr_local_abort(DKS_OTA_LOCAL_TRANSPORT_LAN);
            httpd_resp_set_hdr(req, "Connection", "close");
            (void)send_json_error(req, "400 Bad Request", err[0] ? err : "ota_failed");
            return ESP_FAIL;
        }
        offset += (size_t)r;
        remaining -= (size_t)r;
        if (wdt) {
            (void)esp_task_wdt_reset();
        }
    }
    free(buf);

    if (ota_mgr_local_finish(DKS_OTA_LOCAL_TRANSPORT_LAN, err, sizeof(err)) != ESP_OK) {
        return send_json_error(req, "400 Bad Request", err[0] ? err : "ota_failed");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, "{\"ok\":true,\"restarting\":true}");
}

esp_err_t prov_http_start(void)
{
    if (s_server != NULL) {
        return ESP_OK;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.max_uri_handlers = 8;
    config.max_resp_headers = 8;
    config.lru_purge_enable = true;

    esp_err_t err = httpd_start(&s_server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    static const httpd_uri_t uri_root = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = handle_get_root,
    };
    static const httpd_uri_t uri_info = {
        .uri = "/api/prov/info",
        .method = HTTP_GET,
        .handler = handle_get_info,
    };
    static const httpd_uri_t uri_cmd = {
        .uri = "/api/prov/cmd",
        .method = HTTP_POST,
        .handler = handle_post_cmd,
    };
    static const httpd_uri_t uri_sec2_session = {
        .uri = "/api/prov/sec2/session",
        .method = HTTP_POST,
        .handler = handle_post_sec2_session,
    };
    static const httpd_uri_t uri_sec2_cmd = {
        .uri = "/api/prov/sec2/cmd",
        .method = HTTP_POST,
        .handler = handle_post_sec2_cmd,
    };

    static const httpd_uri_t uri_ota = {
        .uri = "/api/ota",
        .method = HTTP_POST,
        .handler = handle_post_ota,
    };

    (void)httpd_register_uri_handler(s_server, &uri_root);
    (void)httpd_register_uri_handler(s_server, &uri_ota);
    (void)httpd_register_uri_handler(s_server, &uri_info);
    (void)httpd_register_uri_handler(s_server, &uri_cmd);
    (void)httpd_register_uri_handler(s_server, &uri_sec2_session);
    (void)httpd_register_uri_handler(s_server, &uri_sec2_cmd);

    static const httpd_err_code_t k_err_codes[] = {
        HTTPD_400_BAD_REQUEST,           HTTPD_404_NOT_FOUND,
        HTTPD_405_METHOD_NOT_ALLOWED,    HTTPD_408_REQ_TIMEOUT,
        HTTPD_411_LENGTH_REQUIRED,       HTTPD_413_CONTENT_TOO_LARGE,
        HTTPD_414_URI_TOO_LONG,          HTTPD_431_REQ_HDR_FIELDS_TOO_LARGE,
        HTTPD_500_INTERNAL_SERVER_ERROR, HTTPD_501_METHOD_NOT_IMPLEMENTED,
        HTTPD_505_VERSION_NOT_SUPPORTED,
    };
    for (size_t i = 0; i < sizeof(k_err_codes) / sizeof(k_err_codes[0]); i++) {
        (void)httpd_register_err_handler(s_server, k_err_codes[i], json_err_handler);
    }

    ESP_LOGI(TAG, "Provisioning HTTP server started on port %u", (unsigned)config.server_port);
    return ESP_OK;
}

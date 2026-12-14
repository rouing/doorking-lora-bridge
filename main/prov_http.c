#include "prov_http.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "config_store.h"
#include "cJSON.h"
#include "dks_http_check.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "eth_mgr.h"
#include "prov_mgr.h"
#include "setup_page_csp.h"
#include "wifi_mgr.h"

static const char *TAG = "prov_http";

#define PROV_HTTP_MAX_BODY_LEN  1024U
#define PROV_HTTP_RESP_BUF_SIZE 1024U

extern const uint8_t _binary_setup_page_html_start[];
extern const uint8_t _binary_setup_page_html_end[];

static httpd_handle_t s_server = NULL;

static esp_err_t send_json_error(httpd_req_t *req, const char *status, const char *err_code)
{
    char buf[128];
    int n = snprintf(buf, sizeof(buf), "{\"ok\":false,\"error\":\"%s\"}", err_code);
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return ESP_FAIL;
    }
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, n);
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

    const char *hostname = (cfg.hostname[0] != '\0') ? cfg.hostname : CONFIG_DEFAULT_HOSTNAME;
    char bare_host[128] = {0};

    bool host_ok = dks_http_check_host(
        host_hdr,
        eth.has_ip ? eth.ip_str : NULL,
        hostname,
        bare_host,
        sizeof(bare_host));
    if (!host_ok && wifi.connected) {
        host_ok = dks_http_check_host(
            host_hdr,
            wifi.ip_str,
            hostname,
            bare_host,
            sizeof(bare_host));
    }
    if (!host_ok) {
        (void)send_json_error(req, "403 Forbidden", "host_not_allowed");
        return false;
    }

    char origin_hdr[160] = {0};
    size_t origin_len = httpd_req_get_hdr_value_len(req, "Origin");
    if (origin_len > 0) {
        if (origin_len >= sizeof(origin_hdr) ||
            httpd_req_get_hdr_value_str(req, "Origin", origin_hdr, sizeof(origin_hdr)) != ESP_OK ||
            !dks_http_check_origin(origin_hdr, bare_host)) {
            (void)send_json_error(req, "403 Forbidden", "origin_not_allowed");
            return false;
        }
    }

    return true;
}

static esp_err_t handle_get_root(httpd_req_t *req)
{
    if (!validate_host_and_origin(req)) {
        return ESP_OK;
    }

    size_t html_len = (size_t)((uintptr_t)_binary_setup_page_html_end -
                               (uintptr_t)_binary_setup_page_html_start);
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
    esp_err_t err = prov_mgr_build_info_json(resp_buf, sizeof(resp_buf));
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

    char bridge_hdr[16] = {0};
    size_t bridge_len = httpd_req_get_hdr_value_len(req, "X-DKS-Bridge");
    if (bridge_len == 0 || bridge_len >= sizeof(bridge_hdr) ||
        httpd_req_get_hdr_value_str(req, "X-DKS-Bridge", bridge_hdr, sizeof(bridge_hdr)) != ESP_OK ||
        !dks_http_check_bridge_header(bridge_hdr)) {
        return send_json_error(req, "403 Forbidden", "missing_header");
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
    uint8_t timeout_retries = 0;
    while (total_read < (size_t)req->content_len) {
        int r = httpd_req_recv(req, body + total_read, (size_t)req->content_len - total_read);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT) {
                timeout_retries++;
                if (timeout_retries > 3U) {
                    return send_json_error(req, "408 Request Timeout", "request_timeout");
                }
                continue;
            }
            return send_json_error(req, "400 Bad Request", "bad_request");
        }
        timeout_retries = 0;
        total_read += (size_t)r;
    }
    body[total_read] = '\0';

    char resp_buf[PROV_HTTP_RESP_BUF_SIZE];
    esp_err_t err = prov_mgr_handle_json(PROV_CARRIER_LAN, body, resp_buf, sizeof(resp_buf));
    if (err != ESP_OK) {
        return send_json_error(req, "500 Internal Server Error", "internal_error");
    }

    const char *http_status = "200 OK";
    cJSON *resp_json = cJSON_Parse(resp_buf);
    if (resp_json) {
        const cJSON *ok_item = cJSON_GetObjectItemCaseSensitive(resp_json, "ok");
        if (!cJSON_IsTrue(ok_item)) {
            const cJSON *err_item = cJSON_GetObjectItemCaseSensitive(resp_json, "error");
            const char *err_code = (cJSON_IsString(err_item) && err_item->valuestring)
                                       ? err_item->valuestring
                                       : "";
            if (strcmp(err_code, "session_open") == 0 || strcmp(err_code, "busy") == 0) {
                http_status = "409 Conflict";
            } else if (strcmp(err_code, "auth_required") == 0) {
                http_status = "401 Unauthorized";
            } else if (strcmp(err_code, "save_failed") == 0 ||
                       strcmp(err_code, "internal_error") == 0) {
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

    (void)httpd_register_uri_handler(s_server, &uri_root);
    (void)httpd_register_uri_handler(s_server, &uri_info);
    (void)httpd_register_uri_handler(s_server, &uri_cmd);

    static const httpd_err_code_t k_err_codes[] = {
        HTTPD_400_BAD_REQUEST,
        HTTPD_404_NOT_FOUND,
        HTTPD_405_METHOD_NOT_ALLOWED,
        HTTPD_408_REQ_TIMEOUT,
        HTTPD_411_LENGTH_REQUIRED,
        HTTPD_413_CONTENT_TOO_LARGE,
        HTTPD_414_URI_TOO_LONG,
        HTTPD_431_REQ_HDR_FIELDS_TOO_LARGE,
        HTTPD_500_INTERNAL_SERVER_ERROR,
        HTTPD_501_METHOD_NOT_IMPLEMENTED,
        HTTPD_505_VERSION_NOT_SUPPORTED,
    };
    for (size_t i = 0; i < sizeof(k_err_codes) / sizeof(k_err_codes[0]); i++) {
        (void)httpd_register_err_handler(s_server, k_err_codes[i], json_err_handler);
    }

    ESP_LOGI(TAG, "Provisioning HTTP server started on port %u", (unsigned)config.server_port);
    return ESP_OK;
}

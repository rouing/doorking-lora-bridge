#include "ws_bridge.h"

#include <ctype.h>
#include <inttypes.h>
#include <netdb.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include "bridge_proto.h"
#include "cJSON.h"
#include "device_identity.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "eth_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "prov_mgr.h"
#include "usb_serial_host.h"
#include "wifi_mgr.h"

static const char *TAG = "ws_bridge";

#define WS_FALLBACK_RINGBUF_BYTES  (32 * 1024)
#define WS_SERIAL_WRITE_CHUNK      512
#define WS_SERIAL_WRITE_TIMEOUT_MS 2000
#define WS_SEND_TIMEOUT_MS         2000
#define WS_ERROR_RATE_LIMIT_US     (1000000LL)
#define WS_CREDIT_INTERVAL_US      ((int64_t)BRIDGE_CREDIT_INTERVAL_MS * 1000LL)
#define WS_MIN_VALID_EPOCH         1704067200LL /* 2024-01-01T00:00:00Z */

#define WS_OP_CONT   0x00
#define WS_OP_TEXT   0x01
#define WS_OP_BIN    0x02
#define WS_OP_CLOSE  0x08
#define WS_OP_PING   0x09
#define WS_OP_PONG   0x0A

typedef enum {
    ERR_KIND_OVERFLOW = 0,
    ERR_KIND_SERIAL_UNAVAILABLE = 1,
    ERR_KIND_SERIAL_WRITE_TIMEOUT = 2,
    ERR_KIND_USB_DISCONNECTED = 3,
    ERR_KIND_RADIO_COMMAND_MODE = 4,
    ERR_KIND_MAX
} bridge_err_kind_t;

static const char *const k_err_codes[ERR_KIND_MAX] = {
    [ERR_KIND_OVERFLOW] = "overflow",
    [ERR_KIND_SERIAL_UNAVAILABLE] = "serial_unavailable",
    [ERR_KIND_SERIAL_WRITE_TIMEOUT] = "serial_write_timeout",
    [ERR_KIND_USB_DISCONNECTED] = "usb_disconnected",
    [ERR_KIND_RADIO_COMMAND_MODE] = "radio_command_mode",
};

/* Configuration copy */
static char s_server_url[CONFIG_SERVER_URL_MAX];

/* Synchronization primitives */
static SemaphoreHandle_t s_state_mutex = NULL;
static SemaphoreHandle_t s_ws_send_mutex = NULL;
static SemaphoreHandle_t s_rb_mutex = NULL;
static SemaphoreHandle_t s_rb_sem = NULL;
static SemaphoreHandle_t s_conn_done_sem = NULL;

/* Active WebSocket client handle */
static esp_websocket_client_handle_t s_client = NULL;

/* Connection / session / metrics state (protected by s_state_mutex) */
static bool s_connected = false;
static bool s_challenge_received = false;
static bool s_authenticated = false;
static bool s_session_open = false;
static bool s_session_closing = false;
static char s_session_id[65];
static uint64_t s_session_written = 0;
static int64_t s_last_credit_us = 0;
static bool s_clock_synced = false;
static bool s_dns_ok = false;
static bool s_tls_ok = false;
static bool s_server_reached = false;
static bridge_server_state_t s_server_state = BRIDGE_SERVER_STATE_UNKNOWN;
static uint32_t s_ping_sec = BRIDGE_PING_INTERVAL_S;
static char s_last_error[64];
static bool s_flush_rx_pending = false;
static bool s_at_matcher_reset = false;
static uint16_t s_last_close_code = 0;
static int s_last_http_status = 0;
static uint32_t s_backoff_s = 0;
static uint64_t s_rx_bytes = 0;  /* Server -> Serial */
static uint64_t s_tx_bytes = 0;  /* Serial -> Server */
static uint64_t s_dropped = 0;
static int64_t s_connected_at_us = 0;
static int64_t s_last_rx_us = 0;
static int64_t s_last_err_us[ERR_KIND_MAX] = {0};

/* Incoming WS text frame reassembly buffer (accessed only from WS event task) */
static char s_text_buf[BRIDGE_MAX_RX_FRAME_BYTES + 1];
static size_t s_text_len = 0;
static bool s_text_overflow = false;
static uint8_t s_rx_msg_opcode = 0;

/* Server -> Serial PSRAM ring buffer (protected by s_rb_mutex) */
static uint8_t *s_tx_rb = NULL;
static size_t s_tx_rb_cap = 0;
static size_t s_tx_rb_head = 0;
static size_t s_tx_rb_tail = 0;
static size_t s_tx_rb_count = 0;

const char *ws_bridge_server_state_str(bridge_server_state_t state)
{
    switch (state) {
    case BRIDGE_SERVER_STATE_PENDING:
        return "pending";
    case BRIDGE_SERVER_STATE_UNASSIGNED:
        return "unassigned";
    case BRIDGE_SERVER_STATE_ASSIGNED:
        return "assigned";
    default:
        return "unknown";
    }
}

static bridge_server_state_t parse_server_state_str(const char *state_str)
{
    if (!state_str) {
        return BRIDGE_SERVER_STATE_UNKNOWN;
    }
    if (strcmp(state_str, "pending") == 0) {
        return BRIDGE_SERVER_STATE_PENDING;
    }
    if (strcmp(state_str, "unassigned") == 0) {
        return BRIDGE_SERVER_STATE_UNASSIGNED;
    }
    if (strcmp(state_str, "assigned") == 0) {
        return BRIDGE_SERVER_STATE_ASSIGNED;
    }
    return BRIDGE_SERVER_STATE_UNKNOWN;
}

static bool at_seq_scan_chunk(uint8_t win[5], uint8_t *win_len, const uint8_t *data, size_t len)
{
    static const uint8_t k_at_seq[5] = { 0x2B, 0x2B, 0x2B, 0x0D, 0x0A };
    bool matched = false;
    for (size_t i = 0; i < len; i++) {
        if (*win_len < 5) {
            win[(*win_len)++] = data[i];
        } else {
            memmove(win, win + 1, 4);
            win[4] = data[i];
        }
        if (*win_len == 5 && memcmp(win, k_at_seq, 5) == 0) {
            matched = true;
        }
    }
    return matched;
}

static void tx_rb_clear(void)
{
    xSemaphoreTake(s_rb_mutex, portMAX_DELAY);
    s_tx_rb_head = 0;
    s_tx_rb_tail = 0;
    s_tx_rb_count = 0;
    xSemaphoreGive(s_rb_mutex);
}

static size_t tx_rb_used(void)
{
    if (!s_rb_mutex) {
        return 0;
    }
    xSemaphoreTake(s_rb_mutex, portMAX_DELAY);
    size_t used = s_tx_rb_count;
    xSemaphoreGive(s_rb_mutex);
    return used;
}

static size_t tx_rb_push(const uint8_t *data, size_t len)
{
    if (!s_tx_rb || !data || len == 0) {
        return 0;
    }

    xSemaphoreTake(s_rb_mutex, portMAX_DELAY);
    size_t free_space = s_tx_rb_cap - s_tx_rb_count;
    size_t to_write = len < free_space ? len : free_space;

    if (to_write > 0) {
        size_t first = s_tx_rb_cap - s_tx_rb_head;
        if (first > to_write) {
            first = to_write;
        }
        memcpy(s_tx_rb + s_tx_rb_head, data, first);
        size_t second = to_write - first;
        if (second > 0) {
            memcpy(s_tx_rb, data + first, second);
        }
        s_tx_rb_head = (s_tx_rb_head + to_write) % s_tx_rb_cap;
        s_tx_rb_count += to_write;
    }
    xSemaphoreGive(s_rb_mutex);

    if (to_write > 0) {
        xSemaphoreGive(s_rb_sem);
    }
    return to_write;
}

static size_t tx_rb_pop(uint8_t *dst, size_t max_len)
{
    if (!s_tx_rb || !dst || max_len == 0) {
        return 0;
    }

    xSemaphoreTake(s_rb_mutex, portMAX_DELAY);
    size_t to_read = s_tx_rb_count < max_len ? s_tx_rb_count : max_len;
    if (to_read > 0) {
        size_t first = s_tx_rb_cap - s_tx_rb_tail;
        if (first > to_read) {
            first = to_read;
        }
        memcpy(dst, s_tx_rb + s_tx_rb_tail, first);
        size_t second = to_read - first;
        if (second > 0) {
            memcpy(dst + first, s_tx_rb, second);
        }
        s_tx_rb_tail = (s_tx_rb_tail + to_read) % s_tx_rb_cap;
        s_tx_rb_count -= to_read;
    }
    xSemaphoreGive(s_rb_mutex);

    return to_read;
}

static bool ws_send_text_locked(const char *text, size_t len)
{
    if (!text || len == 0 || !s_ws_send_mutex) {
        return false;
    }

    bool ok = false;
    if (xSemaphoreTake(s_ws_send_mutex, pdMS_TO_TICKS(WS_SEND_TIMEOUT_MS)) == pdTRUE) {
        esp_websocket_client_handle_t client = s_client;
        if (client != NULL && esp_websocket_client_is_connected(client)) {
            int sent = esp_websocket_client_send_text(
                client, text, (int)len, pdMS_TO_TICKS(WS_SEND_TIMEOUT_MS));
            ok = (sent == (int)len);
        }
        xSemaphoreGive(s_ws_send_mutex);
    }
    return ok;
}

static bool ws_send_cjson(cJSON *root)
{
    if (!root) {
        return false;
    }
    char *printed = cJSON_PrintUnformatted(root);
    if (!printed) {
        return false;
    }
    bool ok = ws_send_text_locked(printed, strlen(printed));
    cJSON_free(printed);
    return ok;
}

static bool ws_send_bin_locked(const uint8_t *data, size_t len)
{
    if (!data || len == 0 || !s_ws_send_mutex) {
        return false;
    }

    bool ok = false;
    if (xSemaphoreTake(s_ws_send_mutex, pdMS_TO_TICKS(WS_SEND_TIMEOUT_MS)) == pdTRUE) {
        esp_websocket_client_handle_t client = s_client;
        if (client != NULL && esp_websocket_client_is_connected(client)) {
            int sent = esp_websocket_client_send_bin(
                client, (const char *)data, (int)len, pdMS_TO_TICKS(WS_SEND_TIMEOUT_MS));
            ok = (sent == (int)len);
        }
        xSemaphoreGive(s_ws_send_mutex);
    }
    return ok;
}

static void get_active_link(bool *is_wifi_out, int *wifi_rssi_out)
{
    eth_status_t eth;
    wifi_status_t wifi;
    eth_mgr_get_status(&eth);
    wifi_mgr_get_status(&wifi);

    bool is_wifi = (!eth.has_ip && wifi.connected);
    if (is_wifi_out) {
        *is_wifi_out = is_wifi;
    }
    if (wifi_rssi_out) {
        *wifi_rssi_out = (int)wifi.rssi;
    }
}

static void send_hello_msg(void)
{
    usb_host_status_t usb;
    usb_serial_host_get_status(&usb);

    bool is_wifi = false;
    get_active_link(&is_wifi, NULL);

    char msg[256];
    int n = snprintf(msg, sizeof(msg),
                     "{\"type\":\"hello\",\"protocol\":%d,\"firmware\":\"%s\","
                     "\"board\":\"%s\",\"link\":\"%s\",\"serialBaud\":%" PRIu32 ","
                     "\"serialReady\":%s}",
                     BRIDGE_PROTOCOL_VERSION,
                     BRIDGE_FIRMWARE_VERSION,
                     BRIDGE_BOARD_NAME,
                     is_wifi ? "wifi" : "ethernet",
                     usb.baud_rate,
                     usb.connected ? "true" : "false");
    if (n > 0 && (size_t)n < sizeof(msg)) {
        (void)ws_send_text_locked(msg, (size_t)n);
    }
}

static void send_status_msg(bool serial_ready)
{
    usb_host_status_t usb;
    usb_serial_host_get_status(&usb);

    bool is_wifi = false;
    int wifi_rssi = 0;
    get_active_link(&is_wifi, &wifi_rssi);

    uint64_t rx_bytes = 0;
    uint64_t tx_bytes = 0;
    uint64_t dropped = 0;
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    rx_bytes = s_rx_bytes;
    tx_bytes = s_tx_bytes;
    dropped = s_dropped;
    xSemaphoreGive(s_state_mutex);

    uint64_t uptime_s = (uint64_t)(esp_timer_get_time() / 1000000ULL);

    char msg[320];
    int n;
    if (is_wifi) {
        n = snprintf(msg, sizeof(msg),
                     "{\"type\":\"status\",\"serialReady\":%s,\"link\":\"wifi\","
                     "\"serialBaud\":%" PRIu32 ",\"wifiRssi\":%d,"
                     "\"uptimeS\":%" PRIu64 ",\"rxBytes\":%" PRIu64 ","
                     "\"txBytes\":%" PRIu64 ",\"dropped\":%" PRIu64 "}",
                     serial_ready ? "true" : "false",
                     usb.baud_rate,
                     wifi_rssi,
                     uptime_s,
                     rx_bytes,
                     tx_bytes,
                     dropped);
    } else {
        n = snprintf(msg, sizeof(msg),
                     "{\"type\":\"status\",\"serialReady\":%s,\"link\":\"ethernet\","
                     "\"serialBaud\":%" PRIu32 ","
                     "\"uptimeS\":%" PRIu64 ",\"rxBytes\":%" PRIu64 ","
                     "\"txBytes\":%" PRIu64 ",\"dropped\":%" PRIu64 "}",
                     serial_ready ? "true" : "false",
                     usb.baud_rate,
                     uptime_s,
                     rx_bytes,
                     tx_bytes,
                     dropped);
    }
    if (n > 0 && (size_t)n < sizeof(msg)) {
        (void)ws_send_text_locked(msg, (size_t)n);
    }
}

static void send_session_ack(const char *session_id, const char *state)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return;
    }
    cJSON_AddStringToObject(root, "type", "session_ack");
    cJSON_AddStringToObject(root, "id", session_id ? session_id : "");
    cJSON_AddStringToObject(root, "state", state);
    (void)ws_send_cjson(root);
    cJSON_Delete(root);
}

static void send_credit_msg(const char *session_id, uint64_t written)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return;
    }
    cJSON_AddStringToObject(root, "type", "credit");
    cJSON_AddStringToObject(root, "id", session_id ? session_id : "");
    cJSON_AddNumberToObject(root, "written", (double)written);
    (void)ws_send_cjson(root);
    cJSON_Delete(root);
}

static void report_data_loss(bridge_err_kind_t kind, uint64_t lost_bytes)
{
    int64_t now_us = esp_timer_get_time();
    bool should_send = false;

    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    s_dropped += lost_bytes;
    if (s_last_err_us[kind] == 0 || (now_us - s_last_err_us[kind]) >= WS_ERROR_RATE_LIMIT_US) {
        s_last_err_us[kind] = now_us;
        should_send = s_connected && s_authenticated;
    }
    xSemaphoreGive(s_state_mutex);

    if (should_send) {
        char msg[96];
        int n = snprintf(msg, sizeof(msg),
                         "{\"type\":\"error\",\"code\":\"%s\"}",
                         k_err_codes[kind]);
        if (n > 0 && (size_t)n < sizeof(msg)) {
            (void)ws_send_text_locked(msg, (size_t)n);
        }
    }
}

/* Convert UTC calendar date/time to Unix epoch seconds (Howard Hinnant algorithm). */
static int64_t utc_ymdhms_to_epoch(int year, int month, int day, int hour, int minute, int second)
{
    int y = year - (month <= 2 ? 1 : 0);
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153U * (unsigned)(month + (month > 2 ? -3 : 9)) + 2U) / 5U + (unsigned)day - 1U;
    unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    int64_t days = (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
    return days * 86400LL + (int64_t)hour * 3600LL + (int64_t)minute * 60LL + (int64_t)second;
}

static void sync_clock_from_server_time(const cJSON *st_item)
{
    if (!st_item) {
        return;
    }

    int64_t epoch_s = 0;
    suseconds_t usec = 0;

    if (cJSON_IsNumber(st_item)) {
        double val = st_item->valuedouble;
        if (val > 1e12) {
            int64_t ms = (int64_t)val;
            epoch_s = ms / 1000LL;
            usec = (suseconds_t)((ms % 1000LL) * 1000LL);
        } else if (val >= (double)WS_MIN_VALID_EPOCH) {
            epoch_s = (int64_t)val;
            usec = 0;
        }
    } else if (cJSON_IsString(st_item) && st_item->valuestring != NULL) {
        int yr = 0, mo = 0, dy = 0, hr = 0, mn = 0, sc = 0;
        if (sscanf(st_item->valuestring, "%4d-%2d-%2dT%2d:%2d:%2d",
                   &yr, &mo, &dy, &hr, &mn, &sc) == 6 &&
            yr >= 2024 && mo >= 1 && mo <= 12 && dy >= 1 && dy <= 31 &&
            hr >= 0 && hr <= 23 && mn >= 0 && mn <= 59 && sc >= 0 && sc <= 60) {
            epoch_s = utc_ymdhms_to_epoch(yr, mo, dy, hr, mn, sc);
            usec = 0;
        }
    }

    if (epoch_s >= WS_MIN_VALID_EPOCH) {
        struct timeval tv = {
            .tv_sec = (time_t)epoch_s,
            .tv_usec = usec,
        };
        if (settimeofday(&tv, NULL) == 0) {
            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            s_clock_synced = true;
            xSemaphoreGive(s_state_mutex);
            ESP_LOGI(TAG, "System clock synced from serverTime (epoch=%" PRId64 ")", epoch_s);
        }
    }
}

/* Extract lowercase Host header from wss:// URL (include :port only if non-443). */
static bool extract_host_header_from_wss_url(const char *url, char *out, size_t out_size)
{
    if (!url || !out || out_size < 2 || strncmp(url, "wss://", 6) != 0) {
        return false;
    }

    const char *authority = url + 6;
    const char *auth_end = authority;
    while (*auth_end != '\0' && *auth_end != '/' && *auth_end != '?' && *auth_end != '#') {
        auth_end++;
    }
    if (auth_end == authority) {
        return false;
    }

    const char *colon = NULL;
    for (const char *p = authority; p < auth_end; p++) {
        if (*p == ':') {
            colon = p;
            break;
        }
    }

    const char *host_end = colon ? colon : auth_end;
    size_t host_len = (size_t)(host_end - authority);
    if (host_len == 0 || host_len >= out_size) {
        return false;
    }

    for (size_t i = 0; i < host_len; i++) {
        out[i] = (char)tolower((unsigned char)authority[i]);
    }
    out[host_len] = '\0';

    if (colon != NULL && (colon + 1) < auth_end) {
        size_t port_len = (size_t)(auth_end - (colon + 1));
        if (!(port_len == 3 && memcmp(colon + 1, "443", 3) == 0)) {
            if (host_len + 1 + port_len >= out_size) {
                return false;
            }
            out[host_len] = ':';
            memcpy(out + host_len + 1, colon + 1, port_len);
            out[host_len + 1 + port_len] = '\0';
        }
    }

    return true;
}

static void handle_challenge_msg(const cJSON *root)
{
    const cJSON *v_item = cJSON_GetObjectItemCaseSensitive(root, "v");
    if (v_item != NULL && (!cJSON_IsNumber(v_item) || v_item->valueint != BRIDGE_PROTOCOL_VERSION)) {
        ESP_LOGW(TAG, "Unsupported challenge protocol version");
        return;
    }

    const cJSON *nonce_item = cJSON_GetObjectItemCaseSensitive(root, "nonce");
    if (!cJSON_IsString(nonce_item) || !nonce_item->valuestring || nonce_item->valuestring[0] == '\0') {
        ESP_LOGW(TAG, "Challenge missing valid nonce");
        return;
    }

    const cJSON *st_item = cJSON_GetObjectItemCaseSensitive(root, "serverTime");
    if (st_item != NULL) {
        sync_clock_from_server_time(st_item);
    }

    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    s_challenge_received = true;
    xSemaphoreGive(s_state_mutex);

    char host_hdr[144];
    if (!extract_host_header_from_wss_url(s_server_url, host_hdr, sizeof(host_hdr))) {
        ESP_LOGE(TAG, "Failed extracting host header from server_url");
        return;
    }

    const char *device_id = device_identity_get_id();
    const char *spki_b64 = device_identity_get_spki_b64();

    char signed_text[384];
    int signed_len = snprintf(signed_text, sizeof(signed_text),
                              "dks-bridge-auth-v1\n%s\n%s\n%s",
                              host_hdr, device_id, nonce_item->valuestring);
    if (signed_len <= 0 || (size_t)signed_len >= sizeof(signed_text)) {
        ESP_LOGE(TAG, "Challenge signed_text buffer overflow");
        return;
    }

    uint8_t der_sig[80];
    size_t der_len = 0;
    esp_err_t err = device_identity_sign_ecdsa_der(
        (const uint8_t *)signed_text, (size_t)signed_len, der_sig, sizeof(der_sig), &der_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ECDSA DER signing failed: %s", esp_err_to_name(err));
        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        snprintf(s_last_error, sizeof(s_last_error), "ecdsa_sign_failed");
        xSemaphoreGive(s_state_mutex);
        return;
    }

    char sig_b64[128];
    size_t b64_len = 0;
    int ret = mbedtls_base64_encode((unsigned char *)sig_b64, sizeof(sig_b64),
                                    &b64_len, der_sig, der_len);
    if (ret != 0 || b64_len >= sizeof(sig_b64)) {
        ESP_LOGE(TAG, "Signature base64 encode failed (-0x%04X)", (unsigned)(-ret));
        return;
    }
    sig_b64[b64_len] = '\0';

    cJSON *auth = cJSON_CreateObject();
    if (!auth) {
        return;
    }
    cJSON_AddStringToObject(auth, "type", "auth");
    cJSON_AddNumberToObject(auth, "v", BRIDGE_PROTOCOL_VERSION);
    cJSON_AddStringToObject(auth, "deviceId", device_id);
    cJSON_AddStringToObject(auth, "publicKey", spki_b64);
    cJSON_AddStringToObject(auth, "signature", sig_b64);

    if (ws_send_cjson(auth)) {
        ESP_LOGI(TAG, "Sent challenge auth response (host=%s, der=%u B)", host_hdr, (unsigned)der_len);
    } else {
        ESP_LOGW(TAG, "Failed sending challenge auth response");
    }
    cJSON_Delete(auth);
}

static void handle_control_json(const char *json_str)
{
    cJSON *root = cJSON_Parse(json_str);
    if (!root || !cJSON_IsObject(root)) {
        if (root) {
            cJSON_Delete(root);
        }
        ESP_LOGW(TAG, "Ignoring malformed control JSON");
        return;
    }

    const cJSON *type_item = cJSON_GetObjectItemCaseSensitive(root, "type");
    if (!cJSON_IsString(type_item) || !type_item->valuestring) {
        cJSON_Delete(root);
        return;
    }

    const char *msg_type = type_item->valuestring;

    if (strcmp(msg_type, "challenge") == 0) {
        handle_challenge_msg(root);
        cJSON_Delete(root);
        return;
    }

    if (strcmp(msg_type, "welcome") == 0) {
        const cJSON *state_item = cJSON_GetObjectItemCaseSensitive(root, "state");
        bridge_server_state_t welcome_state =
            (cJSON_IsString(state_item) && state_item->valuestring)
                ? parse_server_state_str(state_item->valuestring)
                : BRIDGE_SERVER_STATE_UNKNOWN;

        uint32_t ping_sec = 0;
        bool has_ping_sec = false;
        const cJSON *ping_item = cJSON_GetObjectItemCaseSensitive(root, "pingSec");
        if (ping_item != NULL && cJSON_IsNumber(ping_item) && ping_item->valueint > 0) {
            uint32_t v = (uint32_t)ping_item->valueint;
            if (v > 3600) {
                v = 3600;
            }
            ping_sec = v;
            has_ping_sec = true;
        }

        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        bool already_auth = s_authenticated;
        s_authenticated = true;
        if (welcome_state != BRIDGE_SERVER_STATE_UNKNOWN) {
            s_server_state = welcome_state;
        }
        if (has_ping_sec) {
            s_ping_sec = ping_sec;
        }
        bridge_server_state_t cur_state = s_server_state;
        s_last_error[0] = '\0';
        xSemaphoreGive(s_state_mutex);

        if (has_ping_sec) {
            ESP_LOGI(TAG, "Received welcome; bridge authenticated (state=%s, pingSec=%" PRIu32 ")",
                     ws_bridge_server_state_str(cur_state), ping_sec);
        } else {
            ESP_LOGI(TAG, "Received welcome; bridge authenticated (state=%s)",
                     ws_bridge_server_state_str(cur_state));
        }
        if (!already_auth) {
            send_hello_msg();
        }
        cJSON_Delete(root);
        return;
    }

    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    bool is_auth = s_authenticated;
    xSemaphoreGive(s_state_mutex);

    if (!is_auth) {
        ESP_LOGW(TAG, "Ignoring '%s' message before welcome/authentication", msg_type);
        cJSON_Delete(root);
        return;
    }

    if (strcmp(msg_type, "state") == 0) {
        const cJSON *state_item = cJSON_GetObjectItemCaseSensitive(root, "state");
        if (cJSON_IsString(state_item) && state_item->valuestring) {
            bridge_server_state_t next_state = parse_server_state_str(state_item->valuestring);
            if (next_state != BRIDGE_SERVER_STATE_UNKNOWN) {
                xSemaphoreTake(s_state_mutex, portMAX_DELAY);
                s_server_state = next_state;
                xSemaphoreGive(s_state_mutex);
                ESP_LOGI(TAG, "Server state updated: %s", state_item->valuestring);
            }
        }
    } else if (strcmp(msg_type, "identify") == 0) {
        uint32_t seconds = BRIDGE_IDENTIFY_BLINK_MS / 1000;
        const cJSON *sec_item = cJSON_GetObjectItemCaseSensitive(root, "seconds");
        if (sec_item != NULL && cJSON_IsNumber(sec_item)) {
            if (sec_item->valueint < 1) {
                seconds = 1;
            } else if (sec_item->valueint > 60) {
                seconds = 60;
            } else {
                seconds = (uint32_t)sec_item->valueint;
            }
        }
        prov_mgr_trigger_identify_s(seconds);
    } else if (strcmp(msg_type, "session") == 0) {
        const cJSON *state_item = cJSON_GetObjectItemCaseSensitive(root, "state");
        const cJSON *id_item = cJSON_GetObjectItemCaseSensitive(root, "id");
        const char *req_id = (cJSON_IsString(id_item) && id_item->valuestring) ? id_item->valuestring : "";

        if (cJSON_IsString(state_item) && state_item->valuestring) {
            if (strcmp(state_item->valuestring, "open") == 0) {
                if (usb_serial_host_is_at_mode()) {
                    ESP_LOGW(TAG, "Session open received while radio AT command mode is active");
                    report_data_loss(ERR_KIND_RADIO_COMMAND_MODE, 0);
                }

                tx_rb_clear();
                xSemaphoreTake(s_state_mutex, portMAX_DELAY);
                strncpy(s_session_id, req_id, sizeof(s_session_id) - 1);
                s_session_id[sizeof(s_session_id) - 1] = '\0';
                s_session_written = 0;
                s_last_credit_us = esp_timer_get_time();
                s_flush_rx_pending = true;
                s_at_matcher_reset = true;
                s_session_open = true;
                s_session_closing = false;
                char ack_id[65];
                strncpy(ack_id, s_session_id, sizeof(ack_id) - 1);
                ack_id[sizeof(ack_id) - 1] = '\0';
                xSemaphoreGive(s_state_mutex);

                send_session_ack(ack_id, "open");
                ESP_LOGI(TAG, "Session opened (id=%s, buffers flushed)", ack_id);
            } else if (strcmp(state_item->valuestring, "closed") == 0) {
                xSemaphoreTake(s_state_mutex, portMAX_DELAY);
                if (req_id[0] != '\0') {
                    strncpy(s_session_id, req_id, sizeof(s_session_id) - 1);
                    s_session_id[sizeof(s_session_id) - 1] = '\0';
                }
                s_session_closing = true;
                s_flush_rx_pending = true;
                xSemaphoreGive(s_state_mutex);

                /* Wake writer task so it finishes draining buffered TX bytes and emits session_ack(closed) */
                xSemaphoreGive(s_rb_sem);
                ESP_LOGI(TAG, "Session close requested (draining TX buffer before ack)");
            }
        }
    } else {
        ESP_LOGD(TAG, "Ignoring unknown control message type: %s", msg_type);
    }

    cJSON_Delete(root);
}

static void handle_binary_chunk(const uint8_t *data, size_t len)
{
    if (!data || len == 0) {
        return;
    }

    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    bool allow_rx = s_authenticated && s_session_open && !s_session_closing;
    xSemaphoreGive(s_state_mutex);

    if (!allow_rx) {
        return;
    }

    if (usb_serial_host_is_at_mode()) {
        report_data_loss(ERR_KIND_RADIO_COMMAND_MODE, len);
        return;
    }

    usb_host_status_t usb;
    usb_serial_host_get_status(&usb);
    if (!usb.connected) {
        report_data_loss(ERR_KIND_SERIAL_UNAVAILABLE, len);
        return;
    }

    size_t pushed = tx_rb_push(data, len);
    if (pushed > 0) {
        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        s_rx_bytes += pushed;
        xSemaphoreGive(s_state_mutex);
    }
    if (pushed < len) {
        report_data_loss(ERR_KIND_OVERFLOW, len - pushed);
    }
}

static void ws_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)base;

    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;

    switch (event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "WebSocket connected; awaiting server challenge");
        s_text_len = 0;
        s_text_overflow = false;
        s_rx_msg_opcode = 0;

        tx_rb_clear();
        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        s_connected = true;
        s_challenge_received = false;
        s_authenticated = false;
        s_session_open = false;
        s_session_closing = false;
        s_session_id[0] = '\0';
        s_session_written = 0;
        s_server_state = BRIDGE_SERVER_STATE_UNKNOWN;
        s_ping_sec = BRIDGE_PING_INTERVAL_S;
        s_at_matcher_reset = true;
        s_dns_ok = true;
        s_tls_ok = true;
        s_server_reached = true;
        s_last_error[0] = '\0';
        s_connected_at_us = esp_timer_get_time();
        s_last_rx_us = s_connected_at_us;
        s_last_close_code = 0;
        s_last_http_status = 0;
        s_backoff_s = 0;
        xSemaphoreGive(s_state_mutex);
        break;

    case WEBSOCKET_EVENT_DATA: {
        if (!data) {
            break;
        }
        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        s_last_rx_us = esp_timer_get_time();
        xSemaphoreGive(s_state_mutex);

        uint8_t op = (uint8_t)(data->op_code & 0x0F);

        if (op == WS_OP_CLOSE) {
            if (data->data_ptr != NULL && data->data_len >= 2) {
                uint16_t code = ((uint16_t)(uint8_t)data->data_ptr[0] << 8) |
                                (uint16_t)(uint8_t)data->data_ptr[1];
                xSemaphoreTake(s_state_mutex, portMAX_DELAY);
                s_last_close_code = code;
                xSemaphoreGive(s_state_mutex);
                ESP_LOGW(TAG, "WebSocket close frame received (code=%u)", code);
            }
            break;
        }

        if (op == WS_OP_PING || op == WS_OP_PONG) {
            break;
        }

        if (op == WS_OP_TEXT || (op == WS_OP_CONT && s_rx_msg_opcode == WS_OP_TEXT)) {
            if (op == WS_OP_TEXT && data->payload_offset == 0) {
                s_text_len = 0;
                s_text_overflow = false;
                s_rx_msg_opcode = WS_OP_TEXT;
            }
            if (!s_text_overflow && data->data_ptr != NULL && data->data_len > 0) {
                if (s_text_len + (size_t)data->data_len <= BRIDGE_MAX_RX_FRAME_BYTES) {
                    memcpy(s_text_buf + s_text_len, data->data_ptr, (size_t)data->data_len);
                    s_text_len += (size_t)data->data_len;
                } else {
                    s_text_overflow = true;
                }
            }
            bool frame_complete = (data->payload_offset + data->data_len >= data->payload_len);
            if (data->fin && frame_complete) {
                if (!s_text_overflow) {
                    s_text_buf[s_text_len] = '\0';
                    handle_control_json(s_text_buf);
                } else {
                    ESP_LOGW(TAG, "Dropping oversized control text frame (>%d B)", BRIDGE_MAX_RX_FRAME_BYTES);
                }
                s_text_len = 0;
                s_text_overflow = false;
                s_rx_msg_opcode = 0;
            }
            break;
        }

        if (op == WS_OP_BIN || (op == WS_OP_CONT && s_rx_msg_opcode == WS_OP_BIN)) {
            if (op == WS_OP_BIN && data->payload_offset == 0) {
                s_rx_msg_opcode = WS_OP_BIN;
            }
            if (data->data_ptr != NULL && data->data_len > 0) {
                handle_binary_chunk((const uint8_t *)data->data_ptr, (size_t)data->data_len);
            }
            bool frame_complete = (data->payload_offset + data->data_len >= data->payload_len);
            if (data->fin && frame_complete) {
                s_rx_msg_opcode = 0;
            }
            break;
        }
        break;
    }

    case WEBSOCKET_EVENT_ERROR:
        if (data && data->error_handle.esp_ws_handshake_status_code != 0) {
            int status_code = data->error_handle.esp_ws_handshake_status_code;
            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            s_last_http_status = status_code;
            s_tls_ok = true;
            s_server_reached = true;
            s_authenticated = false;
            if (status_code == 401 || status_code == 403) {
                snprintf(s_last_error, sizeof(s_last_error), "auth_rejected_http_%d", status_code);
            } else {
                snprintf(s_last_error, sizeof(s_last_error), "handshake_http_%d", status_code);
            }
            xSemaphoreGive(s_state_mutex);
            ESP_LOGW(TAG, "WebSocket handshake rejected (HTTP %d)", status_code);
        } else {
            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            if (data && data->error_handle.esp_tls_last_esp_err != 0) {
                s_tls_ok = false;
                snprintf(s_last_error, sizeof(s_last_error), "tls_err_0x%x",
                         (unsigned)data->error_handle.esp_tls_last_esp_err);
            } else {
                snprintf(s_last_error, sizeof(s_last_error), "transport_error");
            }
            xSemaphoreGive(s_state_mutex);
            ESP_LOGW(TAG, "WebSocket transport error");
        }
        break;

    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_FINISH:
        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        s_connected = false;
        s_authenticated = false;
        s_session_open = false;
        s_session_closing = false;
        s_server_state = BRIDGE_SERVER_STATE_UNKNOWN;
        s_ping_sec = BRIDGE_PING_INTERVAL_S;
        s_at_matcher_reset = true;
        xSemaphoreGive(s_state_mutex);
        if (s_conn_done_sem) {
            xSemaphoreGive(s_conn_done_sem);
        }
        break;

    default:
        break;
    }
}

static void ws_serial_writer_task(void *arg)
{
    (void)arg;
    uint8_t chunk[WS_SERIAL_WRITE_CHUNK];
    uint8_t at_win[5] = {0};
    uint8_t at_win_len = 0;

    while (true) {
        size_t n = tx_rb_pop(chunk, sizeof(chunk));

        usb_host_status_t usb_st;
        usb_serial_host_get_status(&usb_st);
        bool reset_matcher = false;
        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        if (s_at_matcher_reset) {
            s_at_matcher_reset = false;
            reset_matcher = true;
        }
        xSemaphoreGive(s_state_mutex);
        if (reset_matcher || !usb_st.connected) {
            at_win_len = 0;
            memset(at_win, 0, sizeof(at_win));
        }

        if (n == 0) {
            /* Check if a graceful session close is waiting for TX drain completion */
            bool finalize_close = false;
            char close_id[65] = {0};

            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            if (s_session_closing && tx_rb_used() == 0) {
                s_session_open = false;
                s_session_closing = false;
                strncpy(close_id, s_session_id, sizeof(close_id) - 1);
                finalize_close = s_connected && s_authenticated;
            }
            xSemaphoreGive(s_state_mutex);

            if (finalize_close) {
                send_session_ack(close_id, "closed");
                ESP_LOGI(TAG, "Session closed after draining TX buffer (id=%s)", close_id);
                continue;
            }

            (void)xSemaphoreTake(s_rb_sem, pdMS_TO_TICKS(100));
            continue;
        }

        if (usb_serial_host_is_at_mode()) {
            ESP_LOGW(TAG, "Serial write blocked by radio AT command mode (%u bytes dropped)", (unsigned)n);
            report_data_loss(ERR_KIND_RADIO_COMMAND_MODE, n);
            continue;
        }

        esp_err_t err = usb_serial_host_write(chunk, n, WS_SERIAL_WRITE_TIMEOUT_MS);
        if (err == ESP_ERR_TIMEOUT) {
            ESP_LOGW(TAG, "Serial write timeout (%u bytes dropped)", (unsigned)n);
            report_data_loss(ERR_KIND_SERIAL_WRITE_TIMEOUT, n);
        } else if (err != ESP_OK) {
            at_win_len = 0;
            memset(at_win, 0, sizeof(at_win));
            ESP_LOGW(TAG, "Serial write failed (%s; %u bytes dropped)", esp_err_to_name(err), (unsigned)n);
            report_data_loss(ERR_KIND_SERIAL_UNAVAILABLE, n);
        } else {
            /* Detect +++\r\n forwarded to the USB stick; report only (NEVER send AT+EXIT). */
            if (at_seq_scan_chunk(at_win, &at_win_len, chunk, n)) {
                ESP_LOGW(TAG, "Detected +++\\r\\n sequence forwarded to USB stick; reporting radio_command_mode");
                report_data_loss(ERR_KIND_RADIO_COMMAND_MODE, 0);
            }

            size_t remaining = tx_rb_used();
            int64_t now_us = esp_timer_get_time();
            bool should_credit = false;
            char credit_id[65] = {0};
            uint64_t written = 0;

            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            s_session_written += n;
            if (s_connected && s_authenticated && (s_session_open || s_session_closing)) {
                if (remaining == 0 || (now_us - s_last_credit_us) >= WS_CREDIT_INTERVAL_US) {
                    s_last_credit_us = now_us;
                    should_credit = true;
                    strncpy(credit_id, s_session_id, sizeof(credit_id) - 1);
                    written = s_session_written;
                }
            }
            xSemaphoreGive(s_state_mutex);

            if (should_credit) {
                send_credit_msg(credit_id, written);
            }
        }
    }
}

static void drain_usb_rx_stream(StreamBufferHandle_t stream)
{
    uint8_t discard[128];
    while (xStreamBufferReceive(stream, discard, sizeof(discard), 0) > 0) {
        /* discard */
    }
}

static void ws_serial_reader_task(void *arg)
{
    (void)arg;
    uint8_t buf[BRIDGE_MAX_TX_FRAME_BYTES];

    while (true) {
        StreamBufferHandle_t stream = usb_serial_host_get_rx_stream();
        if (!stream) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        bool flush_req = s_flush_rx_pending;
        if (flush_req) {
            s_flush_rx_pending = false;
        }
        bool active = s_connected && s_authenticated && s_session_open && !s_session_closing;
        xSemaphoreGive(s_state_mutex);

        if (flush_req) {
            drain_usb_rx_stream(stream);
            continue;
        }

        if (!active) {
            /* Session closed/closing or WS not authenticated: drain and discard incoming serial bytes */
            (void)xStreamBufferReceive(stream, buf, sizeof(buf), pdMS_TO_TICKS(20));
            continue;
        }

        size_t total = xStreamBufferReceive(stream, buf, sizeof(buf), pdMS_TO_TICKS(20));
        if (total == 0) {
            continue;
        }

        /* Re-check session / flush state in case it changed while blocked */
        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        bool flushed_mid_read = s_flush_rx_pending;
        if (flushed_mid_read) {
            s_flush_rx_pending = false;
        }
        active = s_connected && s_authenticated && s_session_open && !s_session_closing;
        xSemaphoreGive(s_state_mutex);

        if (flushed_mid_read) {
            drain_usb_rx_stream(stream);
            continue;
        }
        if (!active) {
            continue;
        }

        /* Coalesce additional serial bytes up to BRIDGE_SERIAL_FLUSH_MS or BRIDGE_MAX_TX_FRAME_BYTES */
        int64_t deadline_us = esp_timer_get_time() + (int64_t)BRIDGE_SERIAL_FLUSH_MS * 1000LL;
        while (total < BRIDGE_MAX_TX_FRAME_BYTES) {
            int64_t rem_us = deadline_us - esp_timer_get_time();
            if (rem_us <= 0) {
                break;
            }
            uint32_t wait_ms = (uint32_t)((rem_us + 999) / 1000);
            size_t more = xStreamBufferReceive(
                stream, buf + total, BRIDGE_MAX_TX_FRAME_BYTES - total, pdMS_TO_TICKS(wait_ms));
            if (more == 0) {
                break;
            }
            total += more;
        }

        if (ws_send_bin_locked(buf, total)) {
            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            s_tx_bytes += total;
            xSemaphoreGive(s_state_mutex);
        }
    }
}

static bool is_network_up(void)
{
    eth_status_t eth;
    wifi_status_t wifi;
    eth_mgr_get_status(&eth);
    wifi_mgr_get_status(&wifi);
    return eth.has_ip || wifi.connected;
}

static uint32_t apply_jitter_20pct(uint32_t base_s)
{
    /* Random jitter in [0.8 * base_s, 1.2 * base_s], minimum 1 s */
    uint32_t pct = 80 + (esp_random() % 41);
    uint32_t res = (base_s * pct + 50) / 100;
    return res < 1 ? 1 : res;
}

static void sleep_backoff(uint32_t delay_s)
{
    int64_t end_us = esp_timer_get_time() + (int64_t)delay_s * 1000000LL;
    while (true) {
        int64_t rem_us = end_us - esp_timer_get_time();
        if (rem_us <= 0) {
            break;
        }
        uint32_t rem_s = (uint32_t)((rem_us + 999999LL) / 1000000LL);
        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        s_backoff_s = rem_s;
        xSemaphoreGive(s_state_mutex);
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    s_backoff_s = 0;
    xSemaphoreGive(s_state_mutex);
}

static bool extract_host_from_wss_url(const char *url, char *host_out, size_t host_out_size)
{
    if (!url || !host_out || host_out_size < 2 || strncmp(url, "wss://", 6) != 0) {
        return false;
    }
    const char *start = url + 6;
    const char *end = start;
    while (*end != '\0' && *end != ':' && *end != '/' && *end != '?' && *end != '#') {
        end++;
    }
    size_t len = (size_t)(end - start);
    if (len == 0 || len >= host_out_size) {
        return false;
    }
    memcpy(host_out, start, len);
    host_out[len] = '\0';
    return true;
}

static bool probe_dns_for_url(const char *url)
{
    char host[128];
    if (!extract_host_from_wss_url(url, host, sizeof(host))) {
        return false;
    }
    struct addrinfo hints = {
        .ai_family = AF_UNSPEC,
        .ai_socktype = SOCK_STREAM,
    };
    struct addrinfo *res = NULL;
    int err = getaddrinfo(host, NULL, &hints, &res);
    if (res != NULL) {
        freeaddrinfo(res);
    }
    return err == 0;
}

static esp_err_t ws_bridge_build_auth_header(char *out, size_t out_size)
{
    const char *device_id = device_identity_get_id();
    if (!device_id || device_id[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }
    int n = snprintf(out, out_size, "%s: %s%s\r\n",
                     BRIDGE_AUTH_HEADER_NAME,
                     BRIDGE_AUTH_HEADER_PREFIX,
                     device_id);
    if (n <= 0 || (size_t)n >= out_size) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* Compute reconnect delay from exact WebSocket close-code & HTTP-refusal table. */
static uint32_t compute_reconnect_backoff_s(uint16_t close_code, int http_status, uint32_t *exp_backoff_s)
{
    switch (close_code) {
    case 1000:
        *exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
        return 1;
    case 1001:
    case 1012:
        *exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
        return 2 + (esp_random() % 9); /* random 2..10 s */
    case 1008:
    case 1009:
        *exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
        return 60;
    case 4001:
        *exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
        return 300;
    case 4002:
        *exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
        return 30;
    case 4003:
        *exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
        return 3600;
    case 4004:
        *exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
        return 300;
    case 4009:
        *exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
        return 60;
    default:
        break;
    }

    switch (http_status) {
    case 400:
        *exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
        return 300;
    case 403:
    case 404:
        *exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
        return 1800;
    case 429:
    case 503:
        *exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
        return 60;
    default:
        break;
    }

    uint32_t delay_s = apply_jitter_20pct(*exp_backoff_s);
    *exp_backoff_s = (*exp_backoff_s * 2 > BRIDGE_BACKOFF_MAX_S)
                         ? BRIDGE_BACKOFF_MAX_S
                         : (*exp_backoff_s * 2);
    return delay_s;
}

static void ws_supervisor_task(void *arg)
{
    (void)arg;

    if (s_server_url[0] == '\0' || !config_store_is_host_allowed(s_server_url)) {
        ESP_LOGW(TAG, "server_url not configured or host not allowed; WebSocket bridge idle");
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(5000));
        }
    }

    uint32_t exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
    int64_t last_status_sent_us = 0;
    char auth_header[128];

    while (true) {
        while (!is_network_up()) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }

        /* Clear stale disconnect signal before creating client */
        (void)xSemaphoreTake(s_conn_done_sem, 0);

        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        s_last_close_code = 0;
        s_last_http_status = 0;
        s_dns_ok = false;
        s_tls_ok = false;
        s_server_reached = false;
        s_authenticated = false;
        s_challenge_received = false;
        s_server_state = BRIDGE_SERVER_STATE_UNKNOWN;
        s_ping_sec = BRIDGE_PING_INTERVAL_S;
        s_last_error[0] = '\0';
        xSemaphoreGive(s_state_mutex);

        if (!probe_dns_for_url(s_server_url)) {
            ESP_LOGW(TAG, "DNS lookup failed for %s", s_server_url);
            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            s_dns_ok = false;
            snprintf(s_last_error, sizeof(s_last_error), "dns_lookup_failed");
            xSemaphoreGive(s_state_mutex);
            sleep_backoff(compute_reconnect_backoff_s(0, 0, &exp_backoff_s));
            continue;
        }

        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        s_dns_ok = true;
        xSemaphoreGive(s_state_mutex);

        auth_header[0] = '\0';
        esp_err_t auth_err = ws_bridge_build_auth_header(auth_header, sizeof(auth_header));
        if (auth_err != ESP_OK) {
            ESP_LOGE(TAG, "Failed building DKS-Bridge auth header: %s", esp_err_to_name(auth_err));
            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            snprintf(s_last_error, sizeof(s_last_error), "auth_header_failed");
            xSemaphoreGive(s_state_mutex);
            sleep_backoff(compute_reconnect_backoff_s(0, 0, &exp_backoff_s));
            continue;
        }

        esp_websocket_client_config_t ws_cfg = {
            .uri = s_server_url,
            .headers = auth_header,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .disable_auto_reconnect = true,
            .ping_interval_sec = BRIDGE_PING_INTERVAL_S,
            .pingpong_timeout_sec = BRIDGE_IDLE_TIMEOUT_S,
            .buffer_size = BRIDGE_MAX_RX_FRAME_BYTES,
            .task_stack = 6144,
            .network_timeout_ms = 10000,
            .reconnect_timeout_ms = 10000,
        };

        ESP_LOGI(TAG, "Connecting to %s", s_server_url);
        esp_websocket_client_handle_t client = esp_websocket_client_init(&ws_cfg);
        if (!client) {
            ESP_LOGE(TAG, "esp_websocket_client_init failed");
            sleep_backoff(compute_reconnect_backoff_s(0, 0, &exp_backoff_s));
            continue;
        }

        esp_websocket_register_events(client, WEBSOCKET_EVENT_ANY, ws_event_handler, NULL);

        xSemaphoreTake(s_ws_send_mutex, portMAX_DELAY);
        s_client = client;
        xSemaphoreGive(s_ws_send_mutex);

        esp_err_t err = esp_websocket_client_start(client);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_websocket_client_start failed: %s", esp_err_to_name(err));
            xSemaphoreTake(s_ws_send_mutex, portMAX_DELAY);
            s_client = NULL;
            xSemaphoreGive(s_ws_send_mutex);
            (void)esp_websocket_client_destroy(client);
            sleep_backoff(compute_reconnect_backoff_s(0, 0, &exp_backoff_s));
            continue;
        }

        bool ever_authenticated = false;
        bool last_serial_ready = false;
        bool last_is_wifi = false;
        uint32_t last_baud_rate = 0;
        bool status_dirty = false;
        int64_t auth_at_us = 0;

        while (true) {
            if (xSemaphoreTake(s_conn_done_sem, pdMS_TO_TICKS(100)) == pdTRUE) {
                break;
            }

            if (!is_network_up()) {
                ESP_LOGW(TAG, "Network down; dropping WebSocket connection");
                break;
            }

            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            bool conn = s_connected;
            bool challenge_rx = s_challenge_received;
            bool authed = s_authenticated;
            bool sess_active = s_session_open || s_session_closing;
            uint32_t ping_sec = s_ping_sec;
            int64_t conn_at_us = s_connected_at_us;
            int64_t last_rx_us = s_last_rx_us;
            int64_t last_credit_us = s_last_credit_us;
            char credit_id[65] = {0};
            uint64_t written = s_session_written;
            if (sess_active) {
                strncpy(credit_id, s_session_id, sizeof(credit_id) - 1);
            }
            xSemaphoreGive(s_state_mutex);

            if (!conn) {
                continue;
            }

            int64_t now_us = esp_timer_get_time();

            /* Enforce 10 s challenge timeout after WS connect */
            if (!challenge_rx &&
                (now_us - conn_at_us) >= (int64_t)BRIDGE_CHALLENGE_TIMEOUT_S * 1000000LL) {
                ESP_LOGW(TAG, "Challenge timeout (%ds); dropping and reconnecting",
                         BRIDGE_CHALLENGE_TIMEOUT_S);
                xSemaphoreTake(s_state_mutex, portMAX_DELAY);
                snprintf(s_last_error, sizeof(s_last_error), "challenge_timeout");
                xSemaphoreGive(s_state_mutex);
                break;
            }

            /* Liveness check: drop if nothing received for BRIDGE_IDLE_TIMEOUT_S (or 2 * pingSec) */
            uint32_t idle_timeout_s = BRIDGE_IDLE_TIMEOUT_S;
            if (ping_sec > 0 && ping_sec * 2 > idle_timeout_s) {
                idle_timeout_s = ping_sec * 2;
            }
            if ((now_us - last_rx_us) >= (int64_t)idle_timeout_s * 1000000LL) {
                ESP_LOGW(TAG, "WebSocket idle timeout (%" PRIu32 "s with no frames); reconnecting",
                         idle_timeout_s);
                break;
            }

            if (!authed) {
                continue;
            }

            if (!ever_authenticated) {
                ever_authenticated = true;
                exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
                usb_host_status_t usb;
                usb_serial_host_get_status(&usb);
                bool cur_is_wifi = false;
                get_active_link(&cur_is_wifi, NULL);
                last_serial_ready = usb.connected;
                last_is_wifi = cur_is_wifi;
                last_baud_rate = usb.baud_rate;
                status_dirty = false;
                auth_at_us = now_us;
            }

            /* Periodic 200 ms flow-control credit while unwritten TX bytes remain */
            if (sess_active && tx_rb_used() > 0 &&
                (now_us - last_credit_us) >= WS_CREDIT_INTERVAL_US) {
                xSemaphoreTake(s_state_mutex, portMAX_DELAY);
                s_last_credit_us = now_us;
                written = s_session_written;
                strncpy(credit_id, s_session_id, sizeof(credit_id) - 1);
                xSemaphoreGive(s_state_mutex);
                send_credit_msg(credit_id, written);
            }

            /* Periodic 60s status + rate-limited (<= 1 per 10s) status on state change */
            usb_host_status_t usb;
            usb_serial_host_get_status(&usb);
            bool cur_is_wifi = false;
            get_active_link(&cur_is_wifi, NULL);

            bool serial_changed = (usb.connected != last_serial_ready);
            bool usb_just_disconnected = (last_serial_ready && !usb.connected);
            bool state_changed = serial_changed ||
                                 (cur_is_wifi != last_is_wifi) ||
                                 (usb.baud_rate != last_baud_rate);

            if (usb_just_disconnected) {
                xSemaphoreTake(s_state_mutex, portMAX_DELAY);
                s_at_matcher_reset = true;
                xSemaphoreGive(s_state_mutex);
                report_data_loss(ERR_KIND_USB_DISCONNECTED, 0);
            }
            if (state_changed) {
                last_serial_ready = usb.connected;
                last_is_wifi = cur_is_wifi;
                last_baud_rate = usb.baud_rate;
                status_dirty = true;
            }

            int64_t status_ref_us = (last_status_sent_us > auth_at_us) ? last_status_sent_us : auth_at_us;
            bool periodic_due = ((now_us - status_ref_us) >= (int64_t)BRIDGE_STATUS_INTERVAL_S * 1000000LL);
            bool min_interval_ok = (last_status_sent_us == 0) ||
                                   ((now_us - last_status_sent_us) >= (int64_t)BRIDGE_STATUS_MIN_INTERVAL_S * 1000000LL);
            if ((status_dirty || periodic_due) && min_interval_ok) {
                last_status_sent_us = now_us;
                status_dirty = false;
                send_status_msg(last_serial_ready);
            }
        }

        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        s_connected = false;
        s_authenticated = false;
        s_challenge_received = false;
        s_session_open = false;
        s_session_closing = false;
        s_server_state = BRIDGE_SERVER_STATE_UNKNOWN;
        s_ping_sec = BRIDGE_PING_INTERVAL_S;
        s_at_matcher_reset = true;
        int http_status = s_last_http_status;
        uint16_t close_code = s_last_close_code;
        xSemaphoreGive(s_state_mutex);

        tx_rb_clear();

        xSemaphoreTake(s_ws_send_mutex, portMAX_DELAY);
        s_client = NULL;
        xSemaphoreGive(s_ws_send_mutex);

        (void)esp_websocket_client_stop(client);
        (void)esp_websocket_client_destroy(client);

        uint32_t delay_s = compute_reconnect_backoff_s(close_code, http_status, &exp_backoff_s);
        if (close_code != 0) {
            ESP_LOGW(TAG, "Disconnected (WS %u); reconnecting in %" PRIu32 "s", close_code, delay_s);
        } else if (http_status != 0) {
            ESP_LOGW(TAG, "Upgrade refused (HTTP %d); reconnecting in %" PRIu32 "s", http_status, delay_s);
        } else {
            ESP_LOGI(TAG, "Reconnecting in %" PRIu32 "s", delay_s);
        }

        sleep_backoff(delay_s);
    }
}

esp_err_t ws_bridge_init(const bridge_config_t *cfg)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    strncpy(s_server_url, cfg->server_url, sizeof(s_server_url) - 1);
    s_server_url[sizeof(s_server_url) - 1] = '\0';

    s_state_mutex = xSemaphoreCreateMutex();
    s_ws_send_mutex = xSemaphoreCreateMutex();
    s_rb_mutex = xSemaphoreCreateMutex();
    s_rb_sem = xSemaphoreCreateBinary();
    s_conn_done_sem = xSemaphoreCreateBinary();
    if (!s_state_mutex || !s_ws_send_mutex || !s_rb_mutex || !s_rb_sem || !s_conn_done_sem) {
        return ESP_ERR_NO_MEM;
    }

    s_tx_rb = (uint8_t *)heap_caps_malloc(BRIDGE_TX_RINGBUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_tx_rb != NULL) {
        s_tx_rb_cap = BRIDGE_TX_RINGBUF_BYTES;
        ESP_LOGI(TAG, "Allocated %u KB Server->Serial ring buffer in PSRAM",
                 (unsigned)(s_tx_rb_cap / 1024));
    } else {
        s_tx_rb = (uint8_t *)heap_caps_malloc(WS_FALLBACK_RINGBUF_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_tx_rb) {
            ESP_LOGE(TAG, "Failed to allocate Server->Serial ring buffer");
            return ESP_ERR_NO_MEM;
        }
        s_tx_rb_cap = WS_FALLBACK_RINGBUF_BYTES;
        ESP_LOGW(TAG, "PSRAM unavailable; allocated %u KB Server->Serial ring buffer in internal RAM",
                 (unsigned)(s_tx_rb_cap / 1024));
    }

    if (xTaskCreate(ws_serial_writer_task, "ws_serial_writer", 4096, NULL, 7, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(ws_serial_reader_task, "ws_serial_reader", 4096, NULL, 7, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(ws_supervisor_task, "ws_supervisor", 6144, NULL, 6, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

void ws_bridge_get_status(ws_bridge_status_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!s_state_mutex) {
        return;
    }

    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    out->connected = s_connected;
    out->session_open = s_session_open;
    out->sntp_synced = s_clock_synced;
    out->dns_ok = s_dns_ok;
    out->tls_ok = s_tls_ok;
    out->server_reached = s_server_reached;
    out->authenticated = s_authenticated;
    out->server_state = s_server_state;
    strncpy(out->last_error, s_last_error, sizeof(out->last_error) - 1);
    out->last_error[sizeof(out->last_error) - 1] = '\0';
    out->last_close_code = s_last_close_code;
    out->last_http_status = s_last_http_status;
    out->backoff_s = s_backoff_s;
    out->rx_bytes = s_rx_bytes;
    out->tx_bytes = s_tx_bytes;
    out->dropped = s_dropped;
    xSemaphoreGive(s_state_mutex);

    out->net_up = is_network_up();
    usb_host_status_t usb;
    usb_serial_host_get_status(&usb);
    out->serial_ready = usb.connected;
    out->tx_buf_used = tx_rb_used();
}

bool ws_bridge_is_session_open(void)
{
    if (!s_state_mutex) {
        return false;
    }
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    bool open = s_session_open;
    xSemaphoreGive(s_state_mutex);
    return open;
}

bool ws_bridge_send_button_short(void)
{
    if (!s_state_mutex) {
        return false;
    }
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    bool can_send = s_connected && s_authenticated;
    xSemaphoreGive(s_state_mutex);

    if (!can_send) {
        return false;
    }

    static const char k_btn_msg[] = "{\"type\":\"button\",\"press\":\"short\"}";
    bool ok = ws_send_text_locked(k_btn_msg, sizeof(k_btn_msg) - 1);
    if (ok) {
        ESP_LOGI(TAG, "Sent button short-press event to server");
    }
    return ok;
}

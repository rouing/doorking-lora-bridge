#include "ws_internal.h"

#if defined(CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE) && !defined(CONFIG_DKS_BENCH_TRUST_TEST_CA)
#error "CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE requires CONFIG_DKS_BENCH_TRUST_TEST_CA=y"
#endif

#include <inttypes.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include "bridge_proto.h"
#include "clock_trust.h"
#include "console.h"
#include "device_identity.h"
#include "dks_backoff.h"
#include "dks_backoff_persist.h"
#include "dks_proto_msg.h"
#include "dks_url_host.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "eth_mgr.h"
#include "freertos/task.h"
#include "net_watchdog.h"
#include "prov_mgr.h"
#include "radio_txn.h"
#include "restart_gate.h"
#include "sec2_mgr.h"
#include "usb_serial_host.h"
#include "wifi_mgr.h"

static const char *TAG = "ws_link";

char s_server_url[CONFIG_SERVER_URL_MAX];

SemaphoreHandle_t s_state_mutex = NULL;
SemaphoreHandle_t s_ws_send_mutex = NULL;
SemaphoreHandle_t s_rb_mutex = NULL;
TaskHandle_t s_writer_task = NULL;
TaskHandle_t s_text_tx_task = NULL;
TaskHandle_t s_supervisor_task = NULL;
SemaphoreHandle_t s_text_pacer_mutex = NULL;
SemaphoreHandle_t s_flush_rx_done_sem = NULL;

esp_websocket_client_handle_t s_client = NULL;

bool s_connected = false;
bool s_challenge_received = false;
bool s_authenticated = false;
bool s_session_open = false;
bool s_session_closing = false;
uint32_t s_session_id = 0;
uint32_t s_session_token = 0;
uint32_t s_session_written = 0;
bool s_clock_synced = false;
bool s_dns_ok = false;
bool s_tls_ok = false;
bool s_server_reached = false;
bridge_server_state_t s_server_state = BRIDGE_SERVER_STATE_UNKNOWN;
uint32_t s_ping_sec = BRIDGE_PING_INTERVAL_S;
char s_last_error[64];
uint32_t s_rx_flush_gen = 0;
bool s_at_matcher_reset = false;
bool s_usb_disconnected_latched = false;
bool s_status_force_immediate = false;
bool s_invalid_id_logged = false;
uint16_t s_last_close_code = 0;
int s_last_http_status = 0;
uint32_t s_backoff_s = 0;
bool s_in_mandated_wait = false;
uint64_t s_rx_bytes = 0;
uint64_t s_tx_bytes = 0;
uint64_t s_dropped = 0;
int64_t s_connected_at_us = 0;
int64_t s_last_rx_us = 0;
int64_t s_last_err_us[ERR_KIND_MAX] = {0};

#if CONFIG_DKS_EXT_BTN_GPIO >= 0
int64_t s_pending_button_deadline_us = 0;
#endif

static RTC_NOINIT_ATTR dks_backoff_rtc_record_t s_backoff_rtc;
static portMUX_TYPE s_rtc_spinlock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_url_hash = 0;
static uint32_t s_initial_backoff_s = 0;
static bool s_backoff_persistable = false;

dks_conn_guard_t s_conn_guard;
dks_credit_pacer_t s_credit_pacer;
dks_close_drain_t s_close_drain;
dks_text_pacer_t s_text_pacer;

/* Incoming WS text frame reassembly buffer (accessed only from WS event task) */
static char s_text_buf[BRIDGE_MAX_RX_FRAME_BYTES + 1];
static size_t s_text_len = 0;
static bool s_text_overflow = false;
static uint8_t s_rx_msg_opcode = 0;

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

static uint32_t esp_rand_u32_cb(void *ctx)
{
    (void)ctx;
    return esp_random();
}

void ws_link_get_active_link(bool *is_wifi_out, int *wifi_rssi_out)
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

/* Feed the bounded network watchdog from supervisor wait points (rate-limited to 1 s). */
static void ws_link_net_wdt_tick(void)
{
    static int64_t s_last_tick_us = 0;
    int64_t now_us = esp_timer_get_time();
    if (s_last_tick_us != 0 && (now_us - s_last_tick_us) < 1000000LL) {
        return;
    }
    s_last_tick_us = now_us;

    eth_status_t eth;
    wifi_status_t wifi;
    eth_mgr_get_status(&eth);
    wifi_mgr_get_status(&wifi);

    wdt_mutex_take(s_state_mutex, "s_state_mutex");
    bool ws_ok = s_connected && s_authenticated;
    xSemaphoreGive(s_state_mutex);

    net_watchdog_tick(eth.link_up || wifi.connected,
                      eth.has_ip || wifi.connected,
                      ws_ok,
                      dks_url_is_valid_wss(s_server_url));
}

/* ---- OTA request / ack rendezvous (console `ota update`) ---- */
static SemaphoreHandle_t s_ota_req_mutex = NULL;
static SemaphoreHandle_t s_ota_ack_sem = NULL;
static portMUX_TYPE s_ota_req_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_ota_ack_pending = false;
static bool s_ota_ack_ok = false;
static char s_ota_ack_version[33];
static char s_ota_ack_error[33];

void ws_link_on_ota_request_ack(bool ok, const char *version, const char *error)
{
    portENTER_CRITICAL(&s_ota_req_lock);
    bool pending = s_ota_ack_pending;
    if (pending) {
        s_ota_ack_ok = ok;
        snprintf(s_ota_ack_version, sizeof(s_ota_ack_version), "%s", version ? version : "");
        snprintf(s_ota_ack_error, sizeof(s_ota_ack_error), "%s", error ? error : "");
    }
    portEXIT_CRITICAL(&s_ota_req_lock);
    if (pending) {
        (void)xSemaphoreGive(s_ota_ack_sem);
    }
}

static bool ota_version_arg_valid(const char *v)
{
    size_t n = v ? strlen(v) : 0U;
    if (n == 0U || n > 32U) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = v[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  c == '.' || c == '-' || c == '_' || c == '+';
        if (!ok) {
            return false;
        }
    }
    return true;
}

esp_err_t ws_bridge_request_ota(const char *version, char *msg_out, size_t msg_cap)
{
    char local[96];
    char *out = (msg_out && msg_cap > 0U) ? msg_out : local;
    size_t cap = (msg_out && msg_cap > 0U) ? msg_cap : sizeof(local);
    out[0] = '\0';

    if (!ota_version_arg_valid(version)) {
        snprintf(out, cap, "invalid version (use 'latest' or e.g. 1.15.0)");
        return ESP_ERR_INVALID_ARG;
    }

    if (s_ota_req_mutex == NULL || s_ota_ack_sem == NULL) {
        snprintf(out, cap, "out_of_memory");
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(s_ota_req_mutex, 0) != pdTRUE) {
        snprintf(out, cap, "busy (another OTA request is in flight)");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = ESP_FAIL;
    wdt_mutex_take(s_state_mutex, "s_state_mutex");
    bool ready = s_connected && s_authenticated;
    xSemaphoreGive(s_state_mutex);
    if (!ready) {
        snprintf(out, cap, "not connected to server (no authenticated WebSocket)");
        ret = ESP_ERR_INVALID_STATE;
        goto done;
    }

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        snprintf(out, cap, "out_of_memory");
        ret = ESP_ERR_NO_MEM;
        goto done;
    }
    cJSON_AddStringToObject(root, "type", "ota_request");
    cJSON_AddStringToObject(root, "version", version);

    (void)xSemaphoreTake(s_ota_ack_sem, 0);
    portENTER_CRITICAL(&s_ota_req_lock);
    s_ota_ack_pending = true;
    portEXIT_CRITICAL(&s_ota_req_lock);

    bool queued = ws_msg_enqueue_cjson(DKS_TEXT_PRIO_4_TELEMETRY, root);
    cJSON_Delete(root);
    if (!queued) {
        snprintf(out, cap, "failed to queue request");
        ret = ESP_ERR_NO_MEM;
    } else {
        bool got = false;
        for (int i = 0; i < 5 && !got; i++) {
            (void)esp_task_wdt_reset();
            got = (xSemaphoreTake(s_ota_ack_sem, pdMS_TO_TICKS(1000)) == pdTRUE);
        }
        if (!got) {
            snprintf(out, cap, "timed out waiting for server acknowledgement (5 s)");
            ret = ESP_ERR_TIMEOUT;
        } else {
            portENTER_CRITICAL(&s_ota_req_lock);
            bool ok = s_ota_ack_ok;
            char ver[sizeof(s_ota_ack_version)];
            char err[sizeof(s_ota_ack_error)];
            memcpy(ver, s_ota_ack_version, sizeof(ver));
            memcpy(err, s_ota_ack_error, sizeof(err));
            portEXIT_CRITICAL(&s_ota_req_lock);
            if (ok) {
                snprintf(out, cap, "OTA update to v%s started; bridge will download, flash, and restart",
                         ver[0] ? ver : version);
                ret = ESP_OK;
            } else {
                snprintf(out, cap, "server refused OTA request: %s", err[0] ? err : "unknown_error");
                ret = ESP_FAIL;
            }
        }
    }
    portENTER_CRITICAL(&s_ota_req_lock);
    s_ota_ack_pending = false;
    portEXIT_CRITICAL(&s_ota_req_lock);

done:
    (void)xSemaphoreGive(s_ota_req_mutex);
    return ret;
}

bool ws_link_is_network_up(void)
{
    eth_status_t eth;
    wifi_status_t wifi;
    eth_mgr_get_status(&eth);
    wifi_mgr_get_status(&wifi);
    return eth.has_ip || wifi.connected;
}

static void ws_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)base;

    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;

    switch (event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "WebSocket connected; awaiting server challenge");
        clock_trust_snapshot_ws_expiry();
        s_text_len = 0;
        s_text_overflow = false;
        s_rx_msg_opcode = 0;

        tx_rb_clear();
        ws_msg_on_connected();

        wdt_mutex_take(s_text_pacer_mutex, "s_text_pacer_mutex");
        dks_text_pacer_reset(&s_text_pacer, esp_timer_get_time());
        xSemaphoreGive(s_text_pacer_mutex);

        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        uint32_t stale_tok = s_session_token;
        s_connected = true;
        s_challenge_received = false;
        s_authenticated = false;
        s_session_open = false;
        s_session_closing = false;
        s_session_id = 0;
        s_session_token = 0;
        s_session_written = 0;
        s_invalid_id_logged = false;
        dks_conn_guard_reset(&s_conn_guard);
        dks_credit_pacer_init(&s_credit_pacer);
        dks_close_drain_init(&s_close_drain);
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
        s_in_mandated_wait = false;
        s_backoff_persistable = false;
        xSemaphoreGive(s_state_mutex);
        portENTER_CRITICAL(&s_rtc_spinlock);
        dks_backoff_persist_clear(&s_backoff_rtc);
        portEXIT_CRITICAL(&s_rtc_spinlock);
        if (stale_tok != 0) {
            usb_serial_host_release(stale_tok);
        }
        break;

    case WEBSOCKET_EVENT_DATA: {
        if (!data) {
            break;
        }
        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        s_last_rx_us = esp_timer_get_time();
        xSemaphoreGive(s_state_mutex);

        uint8_t op = (uint8_t)(data->op_code & 0x0F);

        if (op == WS_OP_CLOSE) {
            if (data->data_ptr != NULL && data->data_len >= 2) {
                uint16_t code = ((uint16_t)(uint8_t)data->data_ptr[0] << 8) |
                                (uint16_t)(uint8_t)data->data_ptr[1];
                wdt_mutex_take(s_state_mutex, "s_state_mutex");
                s_last_close_code = code;
                xSemaphoreGive(s_state_mutex);
                ESP_LOGW(TAG, "WebSocket close frame received (code=%u)", code);
                if (code == 4004U) {
                    ws_bridge_regenerate_claim_code();
                }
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
            wdt_mutex_take(s_state_mutex, "s_state_mutex");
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
            wdt_mutex_take(s_state_mutex, "s_state_mutex");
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
    case WEBSOCKET_EVENT_FINISH: {
        tx_rb_clear();
        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        uint32_t tok = s_session_token;
        bool was_active = (s_session_open || s_session_closing || tok != 0);
        s_connected = false;
        s_authenticated = false;
        s_session_open = false;
        s_session_closing = false;
        s_session_token = 0;
        dks_credit_pacer_on_session_close(&s_credit_pacer);
        dks_close_drain_init(&s_close_drain);
        s_server_state = BRIDGE_SERVER_STATE_UNKNOWN;
        s_ping_sec = BRIDGE_PING_INTERVAL_S;
        s_at_matcher_reset = true;
        xSemaphoreGive(s_state_mutex);
        if (was_active) {
            radio_txn_note_cut_session();
        }
        if (tok != 0) {
            usb_serial_host_release(tok);
        }
        clock_trust_on_disconnect();
        /* sec2/prov/console disconnect hooks run from ws_supervisor_task teardown: this handler
         * runs on websocket_task and must stay minimal (state + give sem only). */
        if (s_supervisor_task != NULL) {
            (void)xTaskNotify(s_supervisor_task, WS_NOTIFY_BIT_CONN_DONE, eSetBits);
        }
        break;
    }

    default:
        break;
    }
}

typedef struct {
    esp_websocket_client_handle_t client;
    SemaphoreHandle_t done_sem;
} ws_destroy_arg_t;

static void ws_destroy_helper_task(void *arg)
{
    ws_destroy_arg_t *ctx = (ws_destroy_arg_t *)arg;
    (void)esp_websocket_client_stop(ctx->client);
    (void)esp_websocket_client_destroy(ctx->client);
    xSemaphoreGive(ctx->done_sem);
    vTaskDelete(NULL);
}

static void watchdog_safe_destroy_client(esp_websocket_client_handle_t client, bool wdt_subscribed)
{
    if (!client) {
        return;
    }
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    if (!done) {
        ESP_LOGE(TAG, "Failed allocating teardown semaphore; restarting");
        (void)dks_restart(DKS_RESTART_REASON_AUTO_RECOVERY, DKS_RESTART_TIMER);
        return;
    }
    ws_destroy_arg_t *arg = (ws_destroy_arg_t *)malloc(sizeof(ws_destroy_arg_t));
    if (!arg) {
        vSemaphoreDelete(done);
        ESP_LOGE(TAG, "Failed allocating teardown context; restarting");
        (void)dks_restart(DKS_RESTART_REASON_AUTO_RECOVERY, DKS_RESTART_TIMER);
        return;
    }
    arg->client = client;
    arg->done_sem = done;

    if (xTaskCreate(ws_destroy_helper_task, "ws_destroy", 4096, arg, 5, NULL) != pdPASS) {
        free(arg);
        vSemaphoreDelete(done);
        ESP_LOGE(TAG, "Failed spawning teardown helper task; restarting");
        (void)dks_restart(DKS_RESTART_REASON_AUTO_RECOVERY, DKS_RESTART_TIMER);
        return;
    }

    /* Wait in 5 s slices up to 60 s max (F2.6 / D-7) */
    for (int i = 0; i < 12; i++) {
        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }
        if (xSemaphoreTake(done, pdMS_TO_TICKS(5000)) == pdTRUE) {
            free(arg);
            vSemaphoreDelete(done);
            return;
        }
    }

    ESP_LOGE(TAG, "WebSocket client teardown hung >60s; restarting");
    if (dks_restart(DKS_RESTART_REASON_AUTO_RECOVERY, DKS_RESTART_TIMER) != ESP_OK) {
        /* Refused (restart already pending/waiting). The helper still owns arg/done, so do
         * not free them. Give the pending restart a bounded grace period, then force. */
        for (int i = 0; i < 6; i++) {
            if (wdt_subscribed) {
                (void)esp_task_wdt_reset();
            }
            if (xSemaphoreTake(done, pdMS_TO_TICKS(5000)) == pdTRUE) {
                free(arg);
                vSemaphoreDelete(done);
                return;
            }
        }
        dks_restart_force_now(DKS_RESTART_REASON_AUTO_RECOVERY);
    }
}

static uint32_t get_pending_btn_remaining_s(void)
{
#if CONFIG_DKS_EXT_BTN_GPIO >= 0
    int64_t deadline_us = s_pending_button_deadline_us;
    if (deadline_us <= 0) {
        return 0U;
    }
    int64_t rem_us = deadline_us - esp_timer_get_time();
    if (rem_us <= 0) {
        return 0U;
    }
    uint32_t rem_s = (uint32_t)((rem_us + 999999LL) / 1000000LL);
    return (rem_s > DKS_BACKOFF_PERSIST_MAX_BTN_S) ? DKS_BACKOFF_PERSIST_MAX_BTN_S : rem_s;
#else
    return 0U;
#endif
}

static bool is_mandated_wait_code(uint16_t close_code, int http_status)
{
    switch (close_code) {
    case 1008U:
    case 1009U:
    case 1013U:
    case 4001U:
    case 4002U:
    case 4003U:
    case 4004U:
    case 4009U:
        return true;
    default:
        break;
    }
    if (http_status >= 300 && http_status <= 399) {
        return true;
    }
    switch (http_status) {
    case 400:
    case 403:
    case 404:
    case 429:
    case 503:
        return true;
    default:
        return false;
    }
}

static void sleep_backoff(uint32_t delay_s, bool wdt_subscribed)
{
    int64_t end_us = esp_timer_get_time() + (int64_t)delay_s * 1000000LL;
    int64_t last_rtc_flush_us = 0;
    while (true) {
        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }
        ws_link_net_wdt_tick();
        wifi_mgr_tick();
        int64_t now_us = esp_timer_get_time();
        int64_t rem_us = end_us - now_us;
        if (rem_us <= 0) {
            break;
        }
        uint32_t rem_s = (uint32_t)((rem_us + 999999LL) / 1000000LL);
        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        s_backoff_s = rem_s;
        xSemaphoreGive(s_state_mutex);

        if (last_rtc_flush_us == 0 || (now_us - last_rtc_flush_us) >= 10000000LL) {
            last_rtc_flush_us = now_us;
            ws_bridge_flush_rtc_state();
        }

        uint32_t slice_ms = 250U;
        if (rem_us < 250000LL) {
            slice_ms = (uint32_t)((rem_us + 999LL) / 1000LL);
            if (slice_ms == 0U) {
                slice_ms = 1U;
            }
        }
        uint32_t nbits = 0;
        if (xTaskNotifyWait(0, WS_NOTIFY_BIT_KICK, &nbits, pdMS_TO_TICKS(slice_ms)) == pdTRUE &&
            (nbits & WS_NOTIFY_BIT_KICK) != 0u) {
            ESP_LOGI(TAG, "Reconnect backoff interrupted by kick notification");
            break;
        }
    }
    wdt_mutex_take(s_state_mutex, "s_state_mutex");
    s_backoff_s = 0;
    s_in_mandated_wait = false;
    s_backoff_persistable = false;
    xSemaphoreGive(s_state_mutex);
    ws_bridge_flush_rtc_state();
}

static bool probe_dns_for_url(const char *url)
{
    char host[128];
    if (!dks_url_signed_host(url, host, sizeof(host))) {
        return false;
    }
    struct addrinfo hints = {
        .ai_family = AF_UNSPEC,
        .ai_socktype = SOCK_STREAM,
    };
    struct addrinfo *res = NULL;
    /* Unsubscribe from the TWDT around the blocking resolver so unreachable DNS cannot panic. */
    bool wdt_sub = (esp_task_wdt_status(NULL) == ESP_OK);
    if (wdt_sub) {
        (void)esp_task_wdt_delete(NULL);
    }
    int err = getaddrinfo(host, NULL, &hints, &res);
    if (wdt_sub) {
        (void)esp_task_wdt_add(NULL);
    }
    if (res != NULL) {
        freeaddrinfo(res);
    }
    return err == 0;
}

static uint32_t compute_reconnect_backoff_s(uint16_t close_code, int http_status, uint32_t *exp_backoff_s)
{
    return dks_backoff_compute(close_code, (int32_t)http_status, exp_backoff_s, esp_rand_u32_cb, NULL);
}

static bool unpublish_client(void)
{
    if (!wdt_mutex_take_for(s_ws_send_mutex, WDT_MUTEX_DEFAULT_SLICES, "s_ws_send_mutex")) {
        /* A sender may still be using the published client. Only a restart can reclaim it safely. */
        dks_restart_force_now(DKS_RESTART_REASON_AUTO_RECOVERY);
        return false;
    }
    s_client = NULL;
    xSemaphoreGive(s_ws_send_mutex);
    return true;
}

static void ws_supervisor_task(void *arg)
{
    (void)arg;
    bool wdt_subscribed = (esp_task_wdt_add(NULL) == ESP_OK);

    if (!dks_url_is_valid_wss(s_server_url)) {
        ESP_LOGW(TAG, "No valid server host configured; WebSocket bridge idle");
        while (true) {
            if (wdt_subscribed) {
                (void)esp_task_wdt_reset();
            }
            ws_link_net_wdt_tick();
            wifi_mgr_tick();
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    uint32_t exp_backoff_s = BRIDGE_BACKOFF_MIN_S;
    int64_t last_status_sent_us = 0;
    char auth_header[128];
    char user_agent[64];
    snprintf(user_agent, sizeof(user_agent), "dks-bridge/%s", esp_app_get_description()->version);

    if (s_initial_backoff_s > 0U) {
        uint32_t wait_s = s_initial_backoff_s;
        s_initial_backoff_s = 0;
        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        s_in_mandated_wait = true;
        s_backoff_persistable = true;
        xSemaphoreGive(s_state_mutex);
        ESP_LOGW(TAG, "Resuming persisted server wait (%" PRIu32 "s remaining)", wait_s);
        sleep_backoff(wait_s, wdt_subscribed);
    }

    while (true) {
        while (!ws_link_is_network_up()) {
            if (wdt_subscribed) {
                (void)esp_task_wdt_reset();
            }
            ws_link_net_wdt_tick();
            wifi_mgr_tick();
            vTaskDelay(pdMS_TO_TICKS(500));
        }

        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }

        /* Clear stale signals before creating client */
        (void)xTaskNotifyStateClear(NULL);
        (void)ulTaskNotifyValueClear(NULL, WS_NOTIFY_BIT_CONN_DONE | WS_NOTIFY_BIT_KICK);

        wdt_mutex_take(s_state_mutex, "s_state_mutex");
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
            wdt_mutex_take(s_state_mutex, "s_state_mutex");
            s_dns_ok = false;
            snprintf(s_last_error, sizeof(s_last_error), "dns_lookup_failed");
            xSemaphoreGive(s_state_mutex);
            sleep_backoff(compute_reconnect_backoff_s(0, 0, &exp_backoff_s), wdt_subscribed);
            continue;
        }

        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        s_dns_ok = true;
        xSemaphoreGive(s_state_mutex);

        auth_header[0] = '\0';
        if (!dks_proto_build_auth_header(device_identity_get_id(), auth_header, sizeof(auth_header))) {
            ESP_LOGE(TAG, "Failed building DKS-Bridge auth header");
            wdt_mutex_take(s_state_mutex, "s_state_mutex");
            snprintf(s_last_error, sizeof(s_last_error), "auth_header_failed");
            xSemaphoreGive(s_state_mutex);
            sleep_backoff(compute_reconnect_backoff_s(0, 0, &exp_backoff_s), wdt_subscribed);
            continue;
        }

        esp_websocket_client_config_t ws_cfg = {
            .uri = s_server_url,
            .headers = auth_header,
            .user_agent = user_agent,
            .crt_bundle_attach = dks_crt_bundle_attach,
            .disable_auto_reconnect = true,
            /* esp_websocket_client 1.8.0 propagates CLOSE/PING/PONG frames by default on its own transport. */
            .ping_interval_sec = BRIDGE_PING_INTERVAL_S,
            .pingpong_timeout_sec = BRIDGE_IDLE_TIMEOUT_S,
            .buffer_size = BRIDGE_MAX_RX_FRAME_BYTES,
            .task_stack = 8192,
            .network_timeout_ms = 10000,
            .reconnect_timeout_ms = 10000,
        };

        ESP_LOGI(TAG, "Connecting to %s", s_server_url);
        esp_websocket_client_handle_t client = esp_websocket_client_init(&ws_cfg);
        if (!client) {
            ESP_LOGE(TAG, "esp_websocket_client_init failed");
            sleep_backoff(compute_reconnect_backoff_s(0, 0, &exp_backoff_s), wdt_subscribed);
            continue;
        }

        esp_websocket_register_events(client, WEBSOCKET_EVENT_ANY, ws_event_handler, NULL);

        if (!wdt_mutex_take_for(s_ws_send_mutex, WDT_MUTEX_DEFAULT_SLICES, "s_ws_send_mutex")) {
            dks_restart_force_now(DKS_RESTART_REASON_AUTO_RECOVERY);
            return;
        }
        s_client = client;
        xSemaphoreGive(s_ws_send_mutex);

        esp_err_t err = esp_websocket_client_start(client);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_websocket_client_start failed: %s", esp_err_to_name(err));
            if (!unpublish_client()) {
                return;
            }
            watchdog_safe_destroy_client(client, wdt_subscribed);
            sleep_backoff(compute_reconnect_backoff_s(0, 0, &exp_backoff_s), wdt_subscribed);
            continue;
        }

        bool ever_authenticated = false;
        bool last_serial_ready = false;
        bool last_is_wifi = false;
        const char *last_radio_state = "ok";
        bool status_dirty = false;
        int64_t auth_at_us = 0;

        while (true) {
            if (wdt_subscribed) {
                (void)esp_task_wdt_reset();
            }

            uint32_t nbits = 0;
            if (xTaskNotifyWait(0, WS_NOTIFY_BIT_CONN_DONE, &nbits, pdMS_TO_TICKS(100)) == pdTRUE &&
                (nbits & WS_NOTIFY_BIT_CONN_DONE) != 0u) {
                break;
            }

            ws_link_net_wdt_tick();
            wifi_mgr_tick();
            if (!ws_link_is_network_up()) {
                ESP_LOGW(TAG, "Network down; dropping WebSocket connection");
                break;
            }

            wdt_mutex_take(s_state_mutex, "s_state_mutex");
            bool conn = s_connected;
            bool challenge_rx = s_challenge_received;
            bool authed = s_authenticated;
            uint32_t ping_sec = s_ping_sec;
            int64_t conn_at_us = s_connected_at_us;
            int64_t last_rx_us = s_last_rx_us;
            bool force_status = s_status_force_immediate;
            s_status_force_immediate = false;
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
                wdt_mutex_take(s_state_mutex, "s_state_mutex");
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
                ws_link_get_active_link(&cur_is_wifi, NULL);
                last_serial_ready = usb.connected;
                last_is_wifi = cur_is_wifi;
                last_radio_state = radio_txn_get_state_str();
                status_dirty = false;
                auth_at_us = now_us;
            }

            /* Periodic 60s status + rate-limited (<= 1 per 10s) status on state change */
            usb_host_status_t usb;
            usb_serial_host_get_status(&usb);
            bool cur_is_wifi = false;
            ws_link_get_active_link(&cur_is_wifi, NULL);

            bool serial_changed = (usb.connected != last_serial_ready);
            bool usb_just_disconnected = (last_serial_ready && !usb.connected);
            const char *cur_radio_state = radio_txn_get_state_str();
            bool radio_changed = (strcmp(cur_radio_state, last_radio_state) != 0);
            bool state_changed = serial_changed || (cur_is_wifi != last_is_wifi) || radio_changed;

            if (usb_just_disconnected) {
                wdt_mutex_take(s_state_mutex, "s_state_mutex");
                s_at_matcher_reset = true;
                xSemaphoreGive(s_state_mutex);
                report_data_loss(ERR_KIND_USB_DISCONNECTED, 0);
            }
            if (state_changed) {
                last_serial_ready = usb.connected;
                last_is_wifi = cur_is_wifi;
                last_radio_state = cur_radio_state;
                status_dirty = true;
            }

            int64_t status_ref_us = (last_status_sent_us > auth_at_us) ? last_status_sent_us : auth_at_us;
            bool periodic_due = ((now_us - status_ref_us) >= (int64_t)BRIDGE_STATUS_INTERVAL_S * 1000000LL);
            bool min_interval_ok = (last_status_sent_us == 0) ||
                                   ((now_us - last_status_sent_us) >= (int64_t)BRIDGE_STATUS_MIN_INTERVAL_S * 1000000LL);
            if (force_status || ((status_dirty || periodic_due) && min_interval_ok)) {
                last_status_sent_us = now_us;
                status_dirty = false;
                send_status_msg(last_serial_ready);
            }
        }

        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        uint32_t tok = s_session_token;
        bool was_active = (s_session_open || s_session_closing || tok != 0);
        s_connected = false;
        s_authenticated = false;
        s_challenge_received = false;
        s_session_open = false;
        s_session_closing = false;
        s_session_token = 0;
        dks_credit_pacer_on_session_close(&s_credit_pacer);
        dks_close_drain_init(&s_close_drain);
        s_server_state = BRIDGE_SERVER_STATE_UNKNOWN;
        s_ping_sec = BRIDGE_PING_INTERVAL_S;
        s_at_matcher_reset = true;
        int http_status = s_last_http_status;
        uint16_t close_code = s_last_close_code;
        xSemaphoreGive(s_state_mutex);

        if (was_active) {
            radio_txn_note_cut_session();
        }
        if (tok != 0) {
            usb_serial_host_release(tok);
        }

        tx_rb_clear();

        if (!unpublish_client()) {
            return;
        }

        watchdog_safe_destroy_client(client, wdt_subscribed);
        clock_trust_on_disconnect();
        sec2_mgr_on_ws_disconnect();
        prov_mgr_on_ws_disconnect();
        console_on_ws_disconnect();

        uint32_t delay_s = compute_reconnect_backoff_s(close_code, http_status, &exp_backoff_s);
        bool mandated = is_mandated_wait_code(close_code, http_status);
        bool persistable = dks_backoff_should_persist(delay_s, mandated);
        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        s_in_mandated_wait = mandated;
        s_backoff_persistable = persistable;
        xSemaphoreGive(s_state_mutex);

        if (close_code != 0) {
            ESP_LOGW(TAG, "Disconnected (WS %u); reconnecting in %" PRIu32 "s", close_code, delay_s);
        } else if (http_status != 0) {
            ESP_LOGW(TAG, "Upgrade refused (HTTP %d); reconnecting in %" PRIu32 "s", http_status, delay_s);
        } else {
            ESP_LOGI(TAG, "Reconnecting in %" PRIu32 "s", delay_s);
        }

        sleep_backoff(delay_s, wdt_subscribed);
    }
}

esp_err_t ws_bridge_init(const bridge_config_t *cfg)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    _Static_assert(CONFIG_SERVER_URL_MAX >= sizeof("wss://" BRIDGE_DEFAULT_PATH)
                                          + DKS_URL_AUTHORITY_MAX - 1U,
                   "WebSocket URL buffer cannot hold the longest server host");
    if (dks_url_parse_host(cfg->server_host, NULL)) {
        snprintf(s_server_url, sizeof(s_server_url), "wss://%s" BRIDGE_DEFAULT_PATH, cfg->server_host);
    }

    s_state_mutex = xSemaphoreCreateMutex();
    s_ws_send_mutex = xSemaphoreCreateMutex();
    s_rb_mutex = xSemaphoreCreateMutex();
    s_text_pacer_mutex = xSemaphoreCreateMutex();
    s_flush_rx_done_sem = xSemaphoreCreateBinary();
    s_ota_req_mutex = xSemaphoreCreateMutex();
    s_ota_ack_sem = xSemaphoreCreateBinary();
    if (!s_ota_req_mutex || !s_ota_ack_sem || !s_state_mutex || !s_ws_send_mutex || !s_rb_mutex ||
        !s_text_pacer_mutex || !s_flush_rx_done_sem) {
        return ESP_ERR_NO_MEM;
    }

    dks_conn_guard_reset(&s_conn_guard);
    dks_credit_pacer_init(&s_credit_pacer);
    dks_close_drain_init(&s_close_drain);
    dks_text_pacer_init(&s_text_pacer, esp_timer_get_time());
    ws_msg_claim_init();

    s_url_hash = dks_backoff_persist_url_hash(s_server_url);
    s_initial_backoff_s = 0;
    if (esp_reset_reason() != ESP_RST_POWERON && s_server_url[0] != '\0') {
        dks_backoff_rtc_record_t rtc_copy;
        portENTER_CRITICAL(&s_rtc_spinlock);
        rtc_copy = s_backoff_rtc;
        portEXIT_CRITICAL(&s_rtc_spinlock);

        uint32_t wait_s = 0;
        uint32_t btn_s = 0;
        if (dks_backoff_persist_decode(&rtc_copy, s_url_hash, &wait_s, &btn_s)) {
            s_initial_backoff_s = wait_s;
#if CONFIG_DKS_EXT_BTN_GPIO >= 0
            if (btn_s > 0U) {
                s_pending_button_deadline_us = esp_timer_get_time() + (int64_t)btn_s * 1000000LL;
            }
#else
            (void)btn_s;
#endif
        }
    } else {
        portENTER_CRITICAL(&s_rtc_spinlock);
        dks_backoff_persist_clear(&s_backoff_rtc);
        portEXIT_CRITICAL(&s_rtc_spinlock);
    }

    esp_err_t rb_err = ws_session_init_ringbuf();
    if (rb_err != ESP_OK) {
        return rb_err;
    }

    if (xTaskCreate(ws_serial_writer_task, "ws_serial_writer", 4096, NULL, 7, &s_writer_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(ws_serial_reader_task, "ws_serial_reader", 6144, NULL, 7, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(ws_text_tx_task, "ws_text_tx", 6144, NULL, 6, &s_text_tx_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(ws_supervisor_task, "ws_supervisor", 8192, NULL, 6, &s_supervisor_task) != pdPASS) {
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

    wdt_mutex_take(s_state_mutex, "s_state_mutex");
    out->connected = s_connected;
    out->session_open = s_session_open;
    out->sntp_synced = s_clock_synced;
    out->dns_ok = s_dns_ok;
    out->tls_ok = s_tls_ok;
    out->server_reached = s_server_reached;
    out->authenticated = s_authenticated;
    out->server_state = s_server_state;
    strlcpy(out->last_error, s_last_error, sizeof(out->last_error));
    out->last_close_code = s_last_close_code;
    out->last_http_status = s_last_http_status;
    out->backoff_s = s_backoff_s;
    out->rx_bytes = s_rx_bytes;
    out->tx_bytes = s_tx_bytes;
    out->dropped = s_dropped;
    xSemaphoreGive(s_state_mutex);

    out->net_up = ws_link_is_network_up();
    usb_host_status_t usb;
    usb_serial_host_get_status(&usb);
    out->serial_ready = usb.connected;
    out->tx_buf_used = tx_rb_used();
}

bool ws_bridge_is_connected(void)
{
    if (!s_state_mutex) {
        return false;
    }
    wdt_mutex_take(s_state_mutex, "s_state_mutex");
    bool ready = s_connected && s_authenticated;
    xSemaphoreGive(s_state_mutex);
    return ready;
}

bool ws_bridge_is_session_open(void)
{
    if (!s_state_mutex) {
        return false;
    }
    wdt_mutex_take(s_state_mutex, "s_state_mutex");
    bool open = s_session_open;
    xSemaphoreGive(s_state_mutex);
    return open;
}

bool ws_bridge_is_session_active(void)
{
    if (!s_state_mutex) {
        return false;
    }
    wdt_mutex_take(s_state_mutex, "s_state_mutex");
    bool active = s_session_open || s_session_closing;
    xSemaphoreGive(s_state_mutex);
    return active;
}

const char *ws_bridge_get_server_stage(void)
{
    if (!ws_link_is_network_up()) {
        return "no_network";
    }
    if (!s_state_mutex) {
        return "dns";
    }
    wdt_mutex_take(s_state_mutex, "s_state_mutex");
    bool conn = s_connected;
    bool authed = s_authenticated;
    bool dns_ok = s_dns_ok;
    bool tls_ok = s_tls_ok;
    xSemaphoreGive(s_state_mutex);

    if (conn && authed) {
        return "connected";
    }
    if (conn) {
        return "auth";
    }
    if (!dns_ok) {
        return "dns";
    }
    if (!tls_ok) {
        return "tls";
    }
    return "upgrade";
}

const char *ws_bridge_get_server_state(void)
{
    if (!s_state_mutex) {
        return "unknown";
    }
    wdt_mutex_take(s_state_mutex, "s_state_mutex");
    bridge_server_state_t st = s_server_state;
    xSemaphoreGive(s_state_mutex);
    return ws_bridge_server_state_str(st);
}

bool ws_bridge_is_mandated_wait(void)
{
    if (!s_state_mutex) {
        return false;
    }
    wdt_mutex_take(s_state_mutex, "s_state_mutex");
    bool m = s_in_mandated_wait;
    xSemaphoreGive(s_state_mutex);
    return m;
}

void ws_bridge_flush_rtc_state(void)
{
    if (!s_state_mutex) {
        return;
    }
    if (s_url_hash == 0U && s_server_url[0] != '\0') {
        s_url_hash = dks_backoff_persist_url_hash(s_server_url);
    }
    uint32_t wait_s = 0U;
    uint32_t btn_s = 0U;
    wdt_mutex_take(s_state_mutex, "s_state_mutex");
    wait_s = s_backoff_persistable ? s_backoff_s : 0U;
    btn_s = get_pending_btn_remaining_s();
    xSemaphoreGive(s_state_mutex);

    dks_backoff_rtc_record_t rec;
    if (dks_backoff_persist_encode(s_url_hash, wait_s, btn_s, &rec)) {
        portENTER_CRITICAL(&s_rtc_spinlock);
        s_backoff_rtc = rec;
        portEXIT_CRITICAL(&s_rtc_spinlock);
    }
}

void ws_bridge_clear_rtc_backoff(void)
{
    if (s_state_mutex) {
        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        s_backoff_s = 0U;
        s_in_mandated_wait = false;
        s_backoff_persistable = false;
#if CONFIG_DKS_EXT_BTN_GPIO >= 0
        s_pending_button_deadline_us = 0;
#endif
        xSemaphoreGive(s_state_mutex);
    }
    s_initial_backoff_s = 0U;
    portENTER_CRITICAL(&s_rtc_spinlock);
    dks_backoff_persist_clear(&s_backoff_rtc);
    portEXIT_CRITICAL(&s_rtc_spinlock);
}

#if CONFIG_DKS_EXT_BTN_GPIO >= 0
void ws_bridge_note_button_press(void)
{
    if (s_state_mutex) {
        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        s_pending_button_deadline_us =
            esp_timer_get_time() + (int64_t)DKS_BACKOFF_PERSIST_MAX_BTN_S * 1000000LL;
        xSemaphoreGive(s_state_mutex);
    }
    ws_bridge_flush_rtc_state();
    if (s_supervisor_task != NULL) {
        (void)xTaskNotify(s_supervisor_task, WS_NOTIFY_BIT_KICK, eSetBits);
    }
}
#endif

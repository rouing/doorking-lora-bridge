#include "ws_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "bridge_proto.h"
#include "admin.h"
#include "clock_trust.h"
#include "console.h"
#include "dks_admin_req.h"
#include "dks_at_profile.h"
#include "dks_clock_floor.h"
#include "dks_proto_msg.h"
#include "dks_session_seq.h"
#include "dks_url_host.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_chip_info.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "device_identity.h"
#include "mbedtls/base64.h"
#include "net_watchdog.h"
#include "ota_mgr.h"
#include "psa/crypto.h"
#include "prov_mgr.h"
#include "radio_txn.h"
#include "restart_gate.h"
#include "sdkconfig.h"
#include "usb_serial_host.h"

static const char *TAG = "ws_msg";

static const char *const k_err_codes[ERR_KIND_MAX] = {
    [ERR_KIND_OVERFLOW] = "overflow",
    [ERR_KIND_SERIAL_UNAVAILABLE] = "serial_unavailable",
    [ERR_KIND_SERIAL_WRITE_TIMEOUT] = "serial_write_timeout",
    [ERR_KIND_USB_DISCONNECTED] = "usb_disconnected",
    [ERR_KIND_RADIO_COMMAND_MODE] = "radio_command_mode",
};

/* UD-F27 = B: Local Claim Code persisted across software restarts in RTC_NOINIT_ATTR */
static RTC_NOINIT_ATTR dks_claim_rtc_record_t s_claim_rtc;
static char s_claim_code[DKS_CLAIM_CODE_BUF_SIZE];
static char s_claim_hash[DKS_CLAIM_HASH_BUF_SIZE];
static bool s_claim_ready = false;

static bool s_ota_marked_valid = false;

/* Pending serverTime from challenge, applied only after welcome (F2.3 / DC-5) */
static bool s_has_pending_server_time = false;
static bool s_pending_st_is_num = false;
static double s_pending_st_num = 0.0;
static char s_pending_st_str[40];

static bool psa_sha256_cb(void *ctx, const uint8_t *data, size_t len, uint8_t digest[32])
{
    (void)ctx;
    size_t out_len = 0;
    psa_status_t st = psa_hash_compute(PSA_ALG_SHA_256, data, len, digest, 32, &out_len);
    return (st == PSA_SUCCESS && out_len == 32U);
}

/* Guards s_claim_code / s_claim_hash / s_claim_ready (copy/flag only, never held across
 * blocking calls: hashing and config_store lookups happen outside the spinlock). */
static portMUX_TYPE s_claim_mux = portMUX_INITIALIZER_UNLOCKED;

/* Publish a freshly computed code+hash (hash == NULL marks the code not ready). Then re-check
 * linked: zeroize may have run while we were hashing, so wipe again if the device got linked. */
static void claim_publish(const char code[DKS_CLAIM_CODE_BUF_SIZE],
                          const char hash[DKS_CLAIM_HASH_BUF_SIZE])
{
    portENTER_CRITICAL(&s_claim_mux);
    memcpy(s_claim_code, code, sizeof(s_claim_code));
    if (hash != NULL) {
        memcpy(s_claim_hash, hash, sizeof(s_claim_hash));
        s_claim_ready = true;
    } else {
        s_claim_ready = false;
        dks_claim_code_zeroize(s_claim_hash, sizeof(s_claim_hash));
    }
    portEXIT_CRITICAL(&s_claim_mux);

    if (hash != NULL && config_store_is_linked()) {
        ws_bridge_zeroize_claim_code();
        return;
    }
    if (hash != NULL) {
        printf("Claim Code: %s\n", code);
        fflush(stdout);
    }
}

static void generate_new_claim_code(void)
{
    uint8_t rand5[5];
    char code[DKS_CLAIM_CODE_BUF_SIZE];
    char hash[DKS_CLAIM_HASH_BUF_SIZE];
    dks_claim_rtc_record_t rec;
    esp_fill_random(rand5, sizeof(rand5));
    (void)dks_claim_code_encode(rand5, code);
    dks_claim_code_zeroize(rand5, sizeof(rand5));
    (void)dks_claim_rtc_encode(code, &rec);
    bool hashed = dks_claim_code_hash(device_identity_get_id(), code, psa_sha256_cb, NULL, hash);
    if (!hashed) {
        ESP_LOGE(TAG, "Failed to compute claim code hash");
    }
    if (config_store_is_linked()) {
        ws_bridge_zeroize_claim_code();
    } else {
        portENTER_CRITICAL(&s_claim_mux);
        s_claim_rtc = rec;
        portEXIT_CRITICAL(&s_claim_mux);
        claim_publish(code, hashed ? hash : NULL);
    }
    dks_claim_code_zeroize(code, sizeof(code));
    dks_claim_code_zeroize(hash, sizeof(hash));
    dks_claim_code_zeroize(&rec, sizeof(rec));
}

void ws_msg_claim_init(void)
{
    if (config_store_is_linked()) {
        ws_bridge_zeroize_claim_code();
        return;
    }
    char code[DKS_CLAIM_CODE_BUF_SIZE];
    if (esp_reset_reason() != ESP_RST_POWERON &&
        dks_claim_rtc_decode(&s_claim_rtc, code)) {
        char hash[DKS_CLAIM_HASH_BUF_SIZE];
        bool hashed = dks_claim_code_hash(device_identity_get_id(), code, psa_sha256_cb, NULL, hash);
        if (!hashed) {
            ESP_LOGE(TAG, "Failed to compute claim code hash");
        }
        claim_publish(code, hashed ? hash : NULL);
        dks_claim_code_zeroize(code, sizeof(code));
        dks_claim_code_zeroize(hash, sizeof(hash));
        return;
    }
    generate_new_claim_code();
}

bool ws_bridge_get_claim_code(char out[10])
{
    if (!out) {
        return false;
    }
    bool ready;
    portENTER_CRITICAL(&s_claim_mux);
    ready = s_claim_ready;
    if (ready) {
        memcpy(out, s_claim_code, DKS_CLAIM_CODE_BUF_SIZE);
    }
    portEXIT_CRITICAL(&s_claim_mux);
    if (!ready) {
        out[0] = '\0';
    }
    return ready;
}

void ws_bridge_zeroize_claim_code(void)
{
    portENTER_CRITICAL(&s_claim_mux);
    s_claim_ready = false;
    dks_claim_code_zeroize(s_claim_code, sizeof(s_claim_code));
    dks_claim_code_zeroize(s_claim_hash, sizeof(s_claim_hash));
    dks_claim_rtc_clear(&s_claim_rtc);
    portEXIT_CRITICAL(&s_claim_mux);
}

void ws_bridge_regenerate_claim_code(void)
{
    if (config_store_is_linked()) {
        ws_bridge_zeroize_claim_code();
        return;
    }
    generate_new_claim_code();
}

bool ws_send_text_locked(const char *text, size_t len)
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

bool ws_send_bin_locked(const uint8_t *data, size_t len)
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

bool ws_msg_enqueue_text(dks_text_prio_t prio, const char *text, size_t len)
{
    if (!text || len == 0 || !s_text_pacer_mutex || !s_text_pacer_sem) {
        return false;
    }
    xSemaphoreTake(s_text_pacer_mutex, portMAX_DELAY);
    bool ok = dks_text_pacer_enqueue(&s_text_pacer, prio, text, len);
    xSemaphoreGive(s_text_pacer_mutex);
    if (ok) {
        xSemaphoreGive(s_text_pacer_sem);
    }
    return ok;
}

bool ws_msg_enqueue_cjson(dks_text_prio_t prio, cJSON *root)
{
    if (!root) {
        return false;
    }
    char *printed = cJSON_PrintUnformatted(root);
    if (!printed) {
        return false;
    }
    bool ok = ws_msg_enqueue_text(prio, printed, strlen(printed));
    cJSON_free(printed);
    return ok;
}

void ws_text_tx_task(void *arg)
{
    (void)arg;
    static char tx_buf[DKS_TEXT_PACER_MAX_MSG + 1U];
    bool wdt_subscribed = (esp_task_wdt_add(NULL) == ESP_OK);

    while (true) {
        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }
        size_t len = 0;
        int64_t next_token_us = INT64_MAX;
        int64_t now_us = esp_timer_get_time();

        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        bool allow_app = dks_conn_guard_can_send_app_msg(&s_conn_guard);
        xSemaphoreGive(s_state_mutex);

        xSemaphoreTake(s_text_pacer_mutex, portMAX_DELAY);
        bool have_msg = dks_text_pacer_dequeue_gated(
            &s_text_pacer, now_us, allow_app, tx_buf, sizeof(tx_buf), &len, &next_token_us);
        xSemaphoreGive(s_text_pacer_mutex);

        if (have_msg) {
            (void)ws_send_text_locked(tx_buf, len);
            continue;
        }

        TickType_t wait_ticks = pdMS_TO_TICKS(1000);
        if (next_token_us != INT64_MAX) {
            int64_t rem_us = next_token_us - now_us;
            if (rem_us <= 0) {
                continue;
            }
            uint32_t wait_ms = (uint32_t)((rem_us + 999LL) / 1000LL);
            if (wait_ms < 1U) {
                wait_ms = 1U;
            } else if (wait_ms > 5000U) {
                wait_ms = 5000U;
            }
            wait_ticks = pdMS_TO_TICKS(wait_ms);
            if (wait_ticks == 0) {
                wait_ticks = 1;
            }
        }
        (void)xSemaphoreTake(s_text_pacer_sem, wait_ticks);
    }
}

void ws_msg_on_connected(void)
{
    s_has_pending_server_time = false;
    s_pending_st_is_num = false;
    s_pending_st_num = 0.0;
    s_pending_st_str[0] = '\0';
}

void ws_bridge_append_features(cJSON *features)
{
    if (!cJSON_IsArray(features)) {
        return;
    }
    cJSON_AddItemToArray(features, cJSON_CreateString("local_setup_page"));
    if (dks_at_profile_validate(dks_at_profile_default())) {
        cJSON_AddItemToArray(features, cJSON_CreateString("radio_at"));
    }
    cJSON_AddItemToArray(features, cJSON_CreateString("admin"));
}

void ws_bridge_populate_features(cJSON *features)
{
    if (!cJSON_IsArray(features)) {
        return;
    }
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    cJSON_AddItemToArray(features, cJSON_CreateString("wifi"));
    cJSON_AddItemToArray(features, cJSON_CreateString("ble"));
#endif
    cJSON_AddItemToArray(features, cJSON_CreateString("local_auth"));
    cJSON_AddItemToArray(features, cJSON_CreateString("console_auth"));
    cJSON_AddItemToArray(features, cJSON_CreateString("ota"));
    if (strcmp(device_identity_get_key_source(), "ecdsa_efuse") == 0) {
        cJSON_AddItemToArray(features, cJSON_CreateString("hw_ecdsa"));
    }
#if CONFIG_DKS_EXT_LED_GPIO >= 0
    cJSON_AddItemToArray(features, cJSON_CreateString("identify_led"));
#endif
#if CONFIG_DKS_EXT_BTN_GPIO >= 0
    cJSON_AddItemToArray(features, cJSON_CreateString("boot_button"));
#endif
    ws_bridge_append_features(features);
}

esp_err_t ws_bridge_send_admin_result(const char *json, size_t len)
{
    if (!json || len == 0 || len > DKS_ADMIN_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!ws_msg_enqueue_text(DKS_TEXT_PRIO_3_ADMIN_RESULT, json, len)) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t ws_bridge_send_console_auth_start(uint32_t id)
{
    char buf[128];
    if (!dks_proto_build_console_auth_start(id, buf, sizeof(buf))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!ws_msg_enqueue_text(DKS_TEXT_PRIO_4_TELEMETRY, buf, strlen(buf))) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t ws_bridge_send_console_gate_assign(uint32_t id, const char *gate_phone)
{
    char buf[256];
    if (!dks_proto_build_console_gate_assign(id, gate_phone, buf, sizeof(buf))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!ws_msg_enqueue_text(DKS_TEXT_PRIO_4_TELEMETRY, buf, strlen(buf))) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t ws_bridge_send_ota_progress(
    const char *release_id,
    uint32_t bytes_written,
    uint32_t total_bytes,
    uint8_t percent)
{
    cJSON *root = dks_proto_build_ota_progress(release_id, bytes_written, total_bytes, percent);
    if (!root) {
        return ESP_ERR_INVALID_ARG;
    }
    bool ok = ws_msg_enqueue_cjson(DKS_TEXT_PRIO_4_TELEMETRY, root);
    cJSON_Delete(root);
    return ok ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t ws_bridge_send_ota_result(
    const char *release_id,
    bool ok,
    const char *error,
    bool restarting)
{
    cJSON *root = dks_proto_build_ota_result(release_id, ok, error, restarting);
    if (!root) {
        return ESP_ERR_INVALID_ARG;
    }
    bool queued = ws_msg_enqueue_cjson(DKS_TEXT_PRIO_4_TELEMETRY, root);
    cJSON_Delete(root);
    return queued ? ESP_OK : ESP_ERR_NO_MEM;
}

void send_hello_msg(void)
{
    usb_host_status_t usb;
    usb_serial_host_get_status(&usb);

    bool is_wifi = false;
    ws_link_get_active_link(&is_wifi, NULL);

    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    char chip_rev[16];
    snprintf(chip_rev, sizeof(chip_rev), "%u.%u",
             (unsigned)(chip_info.revision / 100U),
             (unsigned)(chip_info.revision % 100U));

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    const bool wireless_enabled = true;
#else
    const bool wireless_enabled = false;
#endif

    bool linked = config_store_is_linked();
    char claim_hash_copy[DKS_CLAIM_HASH_BUF_SIZE];
    bool claim_ready;
    portENTER_CRITICAL(&s_claim_mux);
    claim_ready = s_claim_ready;
    if (claim_ready) {
        memcpy(claim_hash_copy, s_claim_hash, sizeof(claim_hash_copy));
    }
    portEXIT_CRITICAL(&s_claim_mux);
    uint32_t local_user_gen = config_store_get_local_user_gen();

    const dks_hello_params_t params = {
        .firmware = esp_app_get_description()->version,
        .board = BRIDGE_BOARD_NAME,
        .board_variant = CONFIG_DKS_BOARD_VARIANT,
        .chip_rev = chip_rev,
        .key_source = device_identity_get_key_source(),
        .link = is_wifi ? "wifi" : "ethernet",
        .serial_ready = usb.connected,
        .linked = linked,
        .local_user_gen = local_user_gen,
        .claim_code_hash = (!linked && claim_ready) ? claim_hash_copy : NULL,
        .wireless_enabled = wireless_enabled,
        .local_auth_enabled = true,
        .console_auth_enabled = true,
        .ota_enabled = true,
        .ext_led_gpio = CONFIG_DKS_EXT_LED_GPIO,
        .ext_btn_gpio = CONFIG_DKS_EXT_BTN_GPIO,
    };

    cJSON *root = dks_proto_build_hello(&params);
    if (root) {
        cJSON *features = cJSON_GetObjectItemCaseSensitive(root, "features");
        ws_bridge_append_features(features);
        (void)ws_msg_enqueue_cjson(DKS_TEXT_PRIO_1_AUTH_HELLO_ACK, root);
        cJSON_Delete(root);
    }
}

void send_status_msg(bool serial_ready)
{
    bool is_wifi = false;
    int wifi_rssi = 0;
    ws_link_get_active_link(&is_wifi, &wifi_rssi);

    uint64_t rx_bytes = 0;
    uint64_t tx_bytes = 0;
    uint64_t dropped = 0;
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    rx_bytes = s_rx_bytes;
    tx_bytes = s_tx_bytes;
    dropped = s_dropped;
    xSemaphoreGive(s_state_mutex);

    const dks_status_params_t params = {
        .serial_ready = serial_ready,
        .is_wifi = is_wifi,
        .wifi_rssi = wifi_rssi,
        .uptime_s = (uint64_t)(esp_timer_get_time() / 1000000ULL),
        .rx_bytes = rx_bytes,
        .tx_bytes = tx_bytes,
        .dropped = dropped,
        .radio = radio_txn_get_state_str(),
        .linked = config_store_is_linked(),
        .local_user_gen = config_store_get_local_user_gen(),
    };

    cJSON *root = dks_proto_build_status(&params);
    if (root) {
        (void)ws_msg_enqueue_cjson(DKS_TEXT_PRIO_4_TELEMETRY, root);
        cJSON_Delete(root);
    }
}

void send_session_ack(uint32_t session_id, const char *state)
{
    cJSON *root = dks_proto_build_session_ack(session_id, state);
    if (root) {
        (void)ws_msg_enqueue_cjson(DKS_TEXT_PRIO_1_AUTH_HELLO_ACK, root);
        cJSON_Delete(root);
    }
}

void send_credit_msg(uint32_t session_id, uint32_t written)
{
    cJSON *root = dks_proto_build_credit(session_id, written);
    if (root) {
        (void)ws_msg_enqueue_cjson(DKS_TEXT_PRIO_2_CREDIT, root);
        cJSON_Delete(root);
    }
}

void ws_msg_drop_pending_credit(void)
{
    if (!s_text_pacer_mutex) {
        return;
    }
    xSemaphoreTake(s_text_pacer_mutex, portMAX_DELAY);
    dks_text_pacer_drop_credit(&s_text_pacer);
    xSemaphoreGive(s_text_pacer_mutex);
}

void send_final_credit_msg(uint32_t session_id, uint32_t written)
{
    ws_msg_drop_pending_credit();
    cJSON *root = dks_proto_build_credit(session_id, written);
    if (root) {
        (void)ws_msg_enqueue_cjson(DKS_TEXT_PRIO_1_AUTH_HELLO_ACK, root);
        cJSON_Delete(root);
    }
}

void report_data_loss(bridge_err_kind_t kind, uint64_t lost_bytes)
{
    int64_t now_us = esp_timer_get_time();
    bool should_send = false;
    bool force_status = false;

    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    s_dropped += lost_bytes;
    bool can_send = s_connected && dks_conn_guard_can_send_app_msg(&s_conn_guard);
    if (kind == ERR_KIND_USB_DISCONNECTED) {
        if (can_send) {
            should_send = true;
            force_status = true;
            s_status_force_immediate = true;
        } else {
            s_usb_disconnected_latched = true;
        }
    } else if (s_last_err_us[kind] == 0 || (now_us - s_last_err_us[kind]) >= WS_ERROR_RATE_LIMIT_US) {
        if (can_send) {
            s_last_err_us[kind] = now_us;
            should_send = true;
        }
    }
    xSemaphoreGive(s_state_mutex);

    if (should_send) {
        char msg[96];
        int n = snprintf(msg, sizeof(msg),
                         "{\"type\":\"error\",\"code\":\"%s\"}",
                         k_err_codes[kind]);
        if (n > 0 && (size_t)n < sizeof(msg)) {
            (void)ws_msg_enqueue_text(DKS_TEXT_PRIO_4_TELEMETRY, msg, (size_t)n);
        }
        if (force_status) {
            usb_host_status_t usb;
            usb_serial_host_get_status(&usb);
            send_status_msg(usb.connected);
        }
    }
}

static void apply_server_time(bool is_num, double num_val, const char *str_val)
{
    int64_t epoch_s = 0;

    if (is_num) {
        if (isfinite(num_val) && num_val >= 0.0 && num_val < 9.0e15) {
            if (num_val > 1e12) {
                int64_t ms = (int64_t)num_val;
                epoch_s = ms / 1000LL;
            } else if (num_val >= (double)WS_MIN_VALID_EPOCH) {
                epoch_s = (int64_t)num_val;
            }
        }
    } else if (str_val != NULL) {
        int yr = 0, mo = 0, dy = 0, hr = 0, mn = 0, sc = 0;
        if (sscanf(str_val, "%4d-%2d-%2dT%2d:%2d:%2d",
                   &yr, &mo, &dy, &hr, &mn, &sc) == 6 &&
            yr >= 2024 && mo >= 1 && mo <= 12 && dy >= 1 && dy <= 31 &&
            hr >= 0 && hr <= 23 && mn >= 0 && mn <= 59 && sc >= 0 && sc <= 60) {
            epoch_s = dks_clock_utc_to_epoch(yr, mo, dy, hr, mn, sc);
        }
    }

    if (epoch_s >= WS_MIN_VALID_EPOCH) {
        if (clock_trust_on_welcome(epoch_s)) {
            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            s_clock_synced = true;
            xSemaphoreGive(s_state_mutex);
        }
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

static void handle_challenge_msg(const cJSON *root)
{
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    bool first_challenge = dks_conn_guard_on_challenge(&s_conn_guard);
    xSemaphoreGive(s_state_mutex);

    if (!first_challenge) {
        ESP_LOGW(TAG, "Ignoring duplicate challenge on connection");
        return;
    }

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

    /* Save serverTime; apply only after welcome (F2.3 / DC-5) */
    const cJSON *st_item = cJSON_GetObjectItemCaseSensitive(root, "serverTime");
    if (st_item != NULL) {
        if (cJSON_IsNumber(st_item)) {
            s_has_pending_server_time = true;
            s_pending_st_is_num = true;
            s_pending_st_num = st_item->valuedouble;
        } else if (cJSON_IsString(st_item) && st_item->valuestring != NULL) {
            s_has_pending_server_time = true;
            s_pending_st_is_num = false;
            strncpy(s_pending_st_str, st_item->valuestring, sizeof(s_pending_st_str) - 1);
            s_pending_st_str[sizeof(s_pending_st_str) - 1] = '\0';
        }
    }

    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    s_challenge_received = true;
    xSemaphoreGive(s_state_mutex);

    char host_hdr[144];
    if (!dks_url_signed_host(s_server_url, host_hdr, sizeof(host_hdr))) {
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

    if (ws_msg_enqueue_cjson(DKS_TEXT_PRIO_1_AUTH_HELLO_ACK, auth)) {
        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        dks_conn_guard_on_auth_sent(&s_conn_guard);
        xSemaphoreGive(s_state_mutex);
        ESP_LOGI(TAG, "Queued challenge auth response (host=%s, der=%u B)", host_hdr, (unsigned)der_len);
    } else {
        ESP_LOGW(TAG, "Failed queuing challenge auth response");
    }
    cJSON_Delete(auth);
}

typedef struct {
    uint32_t req_id;
    uint32_t token;
} ws_session_open_ctx_t;

static bool sess_acquire_cb(void *ctx, dks_session_owner_t *owner_out)
{
    ws_session_open_ctx_t *c = (ws_session_open_ctx_t *)ctx;
    if (usb_serial_host_acquire(USB_SERIAL_OWNER_SESSION, &c->token) == ESP_OK && c->token != 0) {
        if (ota_mgr_is_active()) {
            /* OTA started concurrently: fail open rather than hold the port against it. */
            usb_serial_host_release(c->token);
            c->token = 0;
            if (owner_out) {
                *owner_out = DKS_SESSION_OWNER_NONE;
            }
            return false;
        }
        if (owner_out) {
            *owner_out = DKS_SESSION_OWNER_SESSION;
        }
        return true;
    }
    if (owner_out) {
        usb_serial_owner_t cur = usb_serial_host_get_owner();
        if (cur == USB_SERIAL_OWNER_RCT) {
            *owner_out = DKS_SESSION_OWNER_RCT;
        } else if (cur == USB_SERIAL_OWNER_SESSION) {
            *owner_out = DKS_SESSION_OWNER_SESSION;
        } else {
            *owner_out = DKS_SESSION_OWNER_NONE;
        }
    }
    return false;
}

static void sess_discard_rx_cb(void *ctx)
{
    (void)ctx;
    if (s_flush_rx_done_sem != NULL) {
        (void)xSemaphoreTake(s_flush_rx_done_sem, 0);
    }
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    s_rx_flush_gen++;
    xSemaphoreGive(s_state_mutex);
    if (s_flush_rx_done_sem != NULL) {
        (void)xSemaphoreTake(s_flush_rx_done_sem, pdMS_TO_TICKS(100));
    }
}

static void sess_discard_tx_cb(void *ctx)
{
    (void)ctx;
    tx_rb_clear();
    ws_msg_drop_pending_credit();
}

static bool sess_send_ack_open_cb(void *ctx)
{
    ws_session_open_ctx_t *c = (ws_session_open_ctx_t *)ctx;
    cJSON *ack = dks_proto_build_session_ack(c->req_id, "open");
    if (!ack) {
        return false;
    }
    char *printed = cJSON_PrintUnformatted(ack);
    cJSON_Delete(ack);
    if (!printed) {
        return false;
    }
    /* Runs inside ws_event_handler on websocket_task, which already holds the client's
     * recursive lock. Taking s_ws_send_mutex here would invert the lock order against
     * ws_send_*_locked (s_ws_send_mutex -> client->lock), so send directly. */
    esp_websocket_client_handle_t client = s_client;
    bool ok = false;
    if (client != NULL && esp_websocket_client_is_connected(client)) {
        size_t plen = strlen(printed);
        int sent = esp_websocket_client_send_text(client, printed, (int)plen,
                                                  pdMS_TO_TICKS(WS_SEND_TIMEOUT_MS));
        ok = (sent == (int)plen);
    }
    cJSON_free(printed);
    if (!ok) {
        return false;
    }

    int64_t now_us = esp_timer_get_time();
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    s_session_id = c->req_id;
    s_session_token = c->token;
    s_session_written = 0;
    dks_credit_pacer_on_session_open(&s_credit_pacer, c->req_id, now_us);
    dks_close_drain_init(&s_close_drain);
    /* Do not clear a pending flush request: s_rx_flush_gen is monotonic so the reader still
     * drains stale bytes queued before this open. */
    s_at_matcher_reset = true;
    s_session_open = true;
    s_session_closing = false;
    xSemaphoreGive(s_state_mutex);
    return true;
}

static void sess_release_owner_cb(void *ctx)
{
    ws_session_open_ctx_t *c = (ws_session_open_ctx_t *)ctx;
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    s_session_open = false;
    s_session_closing = false;
    s_session_token = 0;
    xSemaphoreGive(s_state_mutex);
    if (c->token != 0) {
        usb_serial_host_release(c->token);
        c->token = 0;
    }
}

void handle_control_json(const char *json_str)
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
        bool welcome_allowed = dks_conn_guard_on_welcome(&s_conn_guard);
        bool already_auth = s_authenticated;
        bool latched_usb_disc = false;
        bridge_server_state_t cur_state = s_server_state;
        if (welcome_allowed) {
            s_authenticated = true;
            if (welcome_state != BRIDGE_SERVER_STATE_UNKNOWN) {
                s_server_state = welcome_state;
            }
            if (has_ping_sec) {
                s_ping_sec = ping_sec;
            }
            cur_state = s_server_state;
            s_last_error[0] = '\0';
            if (s_usb_disconnected_latched) {
                s_usb_disconnected_latched = false;
                latched_usb_disc = true;
            }
        }
        xSemaphoreGive(s_state_mutex);

        if (!welcome_allowed) {
            ESP_LOGW(TAG, "Ignoring welcome before auth was sent");
            cJSON_Delete(root);
            return;
        }

        if (!s_ota_marked_valid) {
            const esp_partition_t *running = esp_ota_get_running_partition();
            esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
            if (running != NULL &&
                esp_ota_get_state_partition(running, &ota_state) == ESP_OK &&
                ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
                esp_err_t ota_err = esp_ota_mark_app_valid_cancel_rollback();
                if (ota_err == ESP_OK) {
                    ESP_LOGI(TAG, "Marked OTA app valid after first authenticated welcome");
                    s_ota_marked_valid = true;
                    ota_mgr_cancel_rollback_timer();
                } else {
                    ESP_LOGW(TAG, "esp_ota_mark_app_valid_cancel_rollback failed: %s",
                             esp_err_to_name(ota_err));
                }
            } else {
                s_ota_marked_valid = true;
                ota_mgr_cancel_rollback_timer();
            }
        }

        if (s_has_pending_server_time) {
            apply_server_time(s_pending_st_is_num, s_pending_st_num,
                              s_pending_st_is_num ? NULL : s_pending_st_str);
            s_has_pending_server_time = false;
        }

        (void)config_store_commit_trial();
        prov_mgr_on_ws_welcome();
        net_watchdog_note_healthy();

        if (has_ping_sec) {
            ESP_LOGI(TAG, "Received welcome; bridge authenticated (state=%s, pingSec=%" PRIu32 ")",
                     ws_bridge_server_state_str(cur_state), ping_sec);
        } else {
            ESP_LOGI(TAG, "Received welcome; bridge authenticated (state=%s)",
                     ws_bridge_server_state_str(cur_state));
        }

        if (!already_auth) {
            send_hello_msg();
            if (latched_usb_disc) {
                report_data_loss(ERR_KIND_USB_DISCONNECTED, 0);
            }
#if CONFIG_DKS_EXT_BTN_GPIO >= 0
            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            int64_t deadline_us = s_pending_button_deadline_us;
            s_pending_button_deadline_us = 0;
            xSemaphoreGive(s_state_mutex);
            if (deadline_us > 0 && esp_timer_get_time() <= deadline_us) {
                static const char k_btn_msg[] = "{\"type\":\"button\",\"press\":\"short\"}";
                (void)ws_msg_enqueue_text(DKS_TEXT_PRIO_4_TELEMETRY, k_btn_msg, sizeof(k_btn_msg) - 1);
            }
#endif
        }
        if (s_text_pacer_sem) {
            xSemaphoreGive(s_text_pacer_sem);
        }
        cJSON_Delete(root);
        return;
    }

    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    bool is_auth = s_authenticated && dks_conn_guard_can_send_app_msg(&s_conn_guard);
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
        uint32_t req_id = 0;

        if (!dks_proto_parse_session_id(id_item, &req_id)) {
            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            bool log_once = !s_invalid_id_logged;
            s_invalid_id_logged = true;
            xSemaphoreGive(s_state_mutex);
            if (log_once) {
                ESP_LOGW(TAG, "Ignoring session message with invalid non-uint32 id");
            }
            cJSON_Delete(root);
            return;
        }

        if (cJSON_IsString(state_item) && state_item->valuestring) {
            if (strcmp(state_item->valuestring, "open") == 0) {
                if (ota_mgr_is_active()) {
                    cJSON *ack = dks_proto_build_session_ack(req_id, "busy");
                    if (ack) {
                        cJSON_AddStringToObject(ack, "reason", "ota_in_progress");
                        (void)ws_msg_enqueue_cjson(DKS_TEXT_PRIO_1_AUTH_HELLO_ACK, ack);
                        cJSON_Delete(ack);
                    }
                    ESP_LOGW(TAG, "Session open refused: ota_in_progress (id=%" PRIu32 ")", req_id);
                    cJSON_Delete(root);
                    return;
                }
                ws_session_open_ctx_t open_ctx = {
                    .req_id = req_id,
                    .token = 0,
                };
                const dks_session_open_params_t open_params = {
                    .ctx = &open_ctx,
                    .restart_pending = dks_restart_gate_is_pending(),
                    .update_mode_marked = radio_txn_is_update_mode(),
                    .acquire_session = sess_acquire_cb,
                    .discard_rx = sess_discard_rx_cb,
                    .discard_tx = sess_discard_tx_cb,
                    .send_ack_open = sess_send_ack_open_cb,
                    .release_owner = sess_release_owner_cb,
                };
                const char *reason = NULL;
                dks_session_open_status_t st = dks_session_open_exec(&open_params, &reason);
                if (st == DKS_SESSION_OPEN_OK) {
                    ESP_LOGI(TAG, "Session opened (id=%" PRIu32 ", buffers flushed)", req_id);
                } else if (st == DKS_SESSION_OPEN_BUSY) {
                    cJSON *ack = dks_proto_build_session_ack(req_id, "busy");
                    if (ack) {
                        cJSON_AddStringToObject(ack, "reason", reason ? reason : "busy");
                        (void)ws_msg_enqueue_cjson(DKS_TEXT_PRIO_1_AUTH_HELLO_ACK, ack);
                        cJSON_Delete(ack);
                    }
                    ESP_LOGW(TAG, "Session open refused: %s (id=%" PRIu32 ")",
                             reason ? reason : "busy", req_id);
                } else {
                    ESP_LOGW(TAG, "Session open ack failed (id=%" PRIu32 ")", req_id);
                }
            } else if (strcmp(state_item->valuestring, "closed") == 0) {
                int64_t now_us = esp_timer_get_time();
                xSemaphoreTake(s_state_mutex, portMAX_DELAY);
                s_session_id = req_id;
                s_session_closing = true;
                s_rx_flush_gen++;
                dks_close_drain_start(&s_close_drain, now_us);
                xSemaphoreGive(s_state_mutex);

                xSemaphoreGive(s_rb_sem);
                ESP_LOGI(TAG, "Session close requested (draining TX buffer before ack)");
            }
        }
    } else if (strcmp(msg_type, "ota_request_ack") == 0) {
        const cJSON *ok_item = cJSON_GetObjectItemCaseSensitive(root, "ok");
        const cJSON *ver_item = cJSON_GetObjectItemCaseSensitive(root, "version");
        const cJSON *err_item = cJSON_GetObjectItemCaseSensitive(root, "error");
        ws_link_on_ota_request_ack(
            cJSON_IsTrue(ok_item),
            (cJSON_IsString(ver_item) && ver_item->valuestring) ? ver_item->valuestring : NULL,
            (cJSON_IsString(err_item) && err_item->valuestring) ? err_item->valuestring : NULL);
    } else if (strcmp(msg_type, "admin") == 0) {
        xSemaphoreTake(s_state_mutex, portMAX_DELAY);
        bool is_registered = (s_server_state == BRIDGE_SERVER_STATE_UNASSIGNED ||
                              s_server_state == BRIDGE_SERVER_STATE_ASSIGNED);
        xSemaphoreGive(s_state_mutex);
        (void)admin_submit(json_str, strlen(json_str), is_registered);
    } else if (strcmp(msg_type, "console_auth_challenge") == 0 ||
               strcmp(msg_type, "console_auth_result") == 0 ||
               strcmp(msg_type, "console_gate_assign_result") == 0) {
        console_on_ws_console_auth_message(msg_type, json_str);
    } else {
        ESP_LOGD(TAG, "Ignoring unknown control message type: %s", msg_type);
    }

    cJSON_Delete(root);
}

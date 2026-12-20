#include "ota_mgr.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "clock_trust.h"
#include "config_store.h"
#include "dks_restart_policy.h"
#include "esp_app_desc.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_partition.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "psa/crypto.h"
#include "radio_txn.h"
#include "restart_gate.h"
#include "sdkconfig.h"
#include "usb_serial_host.h"
#include "ws_bridge.h"

static const char *TAG = "ota_mgr";

#define OTA_TASK_STACK_BYTES   8192
#define OTA_TASK_PRIO          5
#define OTA_HTTP_SLICE_MS      5000
#define OTA_MAX_STALL_SLICES   12   /* 12 * 5 s = 60 s stall timeout */
#define OTA_MAX_DOWNLOAD_MS    900000ULL /* 15-minute total download deadline */
#define OTA_CHUNK_BUF_BYTES    4096

static SemaphoreHandle_t s_ota_mutex = NULL;

static bool s_active = false;
static bool s_abort_requested = false;
static char s_state[16] = "idle";
static char s_release_id[DKS_OTA_RELEASE_ID_MAX];
static char s_version[DKS_OTA_VERSION_MAX];
static char s_expected_sha256[DKS_OTA_SHA256_HEX_LEN + 1U];
static uint32_t s_expected_size = 0U;
static uint32_t s_bytes_written = 0U;
static uint8_t s_percent = 0U;

static bool s_has_last_result = false;
static bool s_last_ok = false;
static char s_last_release_id[DKS_OTA_RELEASE_ID_MAX];
static char s_last_error[32];

static dks_rollback_deadline_t s_rollback_deadline;
static bool s_rollback_triggered = false;

/* Off-stack buffers for the 8 KB ota_task */
static char s_ota_url[DKS_OTA_URL_MAX];
static char s_ota_token[DKS_OTA_TOKEN_MAX];
static char s_auth_header[DKS_OTA_TOKEN_MAX + 16U];
static uint8_t s_hdr_buf[DKS_OTA_APP_DESC_MIN_LEN];
static uint8_t s_chunk_buf[OTA_CHUNK_BUF_BYTES];

/* Local streaming OTA session (guarded by s_ota_mutex). */
#define OTA_LOCAL_IDLE_TIMEOUT_US (120ULL * 1000000ULL)
static struct {
    bool active;
    bool ota_begun;
    bool hash_begun;
    ota_local_transport_t transport;
    esp_ota_handle_t handle;
    const esp_partition_t *part;
    psa_hash_operation_t hash;
    size_t total;
    size_t written;
    size_t hdr_len;
    uint8_t hdr_buf[DKS_OTA_APP_DESC_MIN_LEN];
    uint8_t expected_sha[32];
    char token[OTA_MGR_LOCAL_TOKEN_HEX_LEN + 1U];
    int64_t last_activity_us;
} s_local;

static bool partition_is_pending_verify(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    if (running == NULL) {
        return false;
    }
    if (esp_ota_get_state_partition(running, &st) != ESP_OK) {
        return false;
    }
    return st == ESP_OTA_IMG_PENDING_VERIFY;
}

static uint64_t now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000ULL);
}

static bool hex_to_bytes32(const char *hex, uint8_t out[32])
{
    if (!hex || strlen(hex) != 64U) {
        return false;
    }
    for (size_t i = 0U; i < 32U; i++) {
        unsigned char hi = (unsigned char)hex[i * 2U];
        unsigned char lo = (unsigned char)hex[i * 2U + 1U];
        uint8_t h = 0;
        uint8_t l = 0;

        if (hi >= '0' && hi <= '9') {
            h = (uint8_t)(hi - '0');
        } else if (hi >= 'a' && hi <= 'f') {
            h = (uint8_t)(hi - 'a' + 10);
        } else if (hi >= 'A' && hi <= 'F') {
            h = (uint8_t)(hi - 'A' + 10);
        } else {
            return false;
        }

        if (lo >= '0' && lo <= '9') {
            l = (uint8_t)(lo - '0');
        } else if (lo >= 'a' && lo <= 'f') {
            l = (uint8_t)(lo - 'a' + 10);
        } else if (lo >= 'A' && lo <= 'F') {
            l = (uint8_t)(lo - 'A' + 10);
        } else {
            return false;
        }

        out[i] = (uint8_t)((h << 4U) | l);
    }
    return true;
}

static bool is_abort_requested(void)
{
    bool aborted = false;
    if (s_ota_mutex) {
        xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
        aborted = s_abort_requested;
        xSemaphoreGive(s_ota_mutex);
    }
    return aborted;
}

static void update_progress_state(
    dks_ota_progress_throttle_t *throttle,
    const char *release_id,
    uint32_t bytes_written,
    uint32_t total_bytes)
{
    uint8_t pct = dks_ota_calc_percent(bytes_written, total_bytes);
    if (s_ota_mutex) {
        xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
        s_bytes_written = bytes_written;
        s_percent = pct;
        xSemaphoreGive(s_ota_mutex);
    }

    uint8_t send_pct = 0U;
    if (dks_ota_progress_should_send(throttle, bytes_written, total_bytes, now_ms(), &send_pct)) {
        (void)ws_bridge_send_ota_progress(release_id, bytes_written, total_bytes, send_pct);
    }
}

static void set_ota_state_str(const char *state)
{
    if (s_ota_mutex) {
        xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
        snprintf(s_state, sizeof(s_state), "%s", state);
        xSemaphoreGive(s_ota_mutex);
    }
}

static void ota_task(void *arg)
{
    (void)arg;
    bool wdt_subscribed = (esp_task_wdt_add(NULL) == ESP_OK);

    dks_ota_err_t final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
    bool ota_ok = false;
    bool restarting = false;
    bool aborted_by_req = false;

    esp_http_client_handle_t client = NULL;
    esp_ota_handle_t ota_handle = 0;
    bool ota_begun = false;
    psa_hash_operation_t hash_op = PSA_HASH_OPERATION_INIT;
    bool hash_begun = false;

    char release_id[DKS_OTA_RELEASE_ID_MAX];
    char expected_sha256[DKS_OTA_SHA256_HEX_LEN + 1U];
    uint32_t expected_size = 0U;

    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    snprintf(release_id, sizeof(release_id), "%s", s_release_id);
    snprintf(expected_sha256, sizeof(expected_sha256), "%s", s_expected_sha256);
    expected_size = s_expected_size;
    xSemaphoreGive(s_ota_mutex);

    const esp_partition_t *update_part = esp_ota_get_next_update_partition(NULL);
    if (update_part == NULL || !dks_ota_is_valid_size(expected_size, update_part->size)) {
        ESP_LOGE(TAG, "No valid OTA update partition for size=%" PRIu32, expected_size);
        final_err = DKS_OTA_ERR_VERIFY_FAILED;
        goto cleanup;
    }

    esp_http_client_config_t http_cfg = {
        .url = s_ota_url,
        .method = HTTP_METHOD_GET,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .crt_bundle_attach = dks_crt_bundle_attach,
        .timeout_ms = OTA_HTTP_SLICE_MS,
        .disable_auto_redirect = true,
        .buffer_size = OTA_CHUNK_BUF_BYTES,
        .buffer_size_tx = 1024,
    };

    client = esp_http_client_init(&http_cfg);
    if (client == NULL) {
        ESP_LOGE(TAG, "esp_http_client_init failed");
        final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
        goto cleanup;
    }

    int hdr_n = snprintf(s_auth_header, sizeof(s_auth_header), "Bearer %s", s_ota_token);
    mbedtls_platform_zeroize(s_ota_token, sizeof(s_ota_token));
    if (hdr_n <= 0 || (size_t)hdr_n >= sizeof(s_auth_header) ||
        esp_http_client_set_header(client, "Authorization", s_auth_header) != ESP_OK) {
        mbedtls_platform_zeroize(s_auth_header, sizeof(s_auth_header));
        ESP_LOGE(TAG, "Failed setting Authorization header");
        final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
        goto cleanup;
    }
    mbedtls_platform_zeroize(s_auth_header, sizeof(s_auth_header));

    if (wdt_subscribed) {
        (void)esp_task_wdt_reset();
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_http_client_open failed: %s", esp_err_to_name(err));
        final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
        goto cleanup;
    }

    if (wdt_subscribed) {
        (void)esp_task_wdt_reset();
    }

    int64_t content_len = esp_http_client_fetch_headers(client);
    int status_code = esp_http_client_get_status_code(client);
    dks_ota_err_t status_err = dks_ota_map_http_status(status_code);
    if (status_err != DKS_OTA_OK) {
        ESP_LOGW(TAG, "OTA HTTP refused (status=%d)", status_code);
        final_err = status_err;
        goto cleanup;
    }

    if (content_len != (int64_t)expected_size) {
        ESP_LOGW(TAG, "OTA Content-Length mismatch (got=%" PRId64 ", expected=%" PRIu32 ")",
                 content_len, expected_size);
        final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
        goto cleanup;
    }

    /* G-4 / C-13: accumulate >= 288 bytes in RAM and verify magic + project_name BEFORE esp_ota_begin */
    uint64_t download_start_ms = now_ms();
    size_t hdr_len = 0U;
    int stall_slices = 0;
    while (hdr_len < DKS_OTA_APP_DESC_MIN_LEN) {
        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }
        if ((now_ms() - download_start_ms) >= OTA_MAX_DOWNLOAD_MS) {
            ESP_LOGW(TAG, "OTA total download deadline (15 min) exceeded");
            final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
            goto cleanup;
        }
        if (is_abort_requested()) {
            aborted_by_req = true;
            final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
            goto cleanup;
        }

        int r = esp_http_client_read(
            client, (char *)(s_hdr_buf + hdr_len), (int)(DKS_OTA_APP_DESC_MIN_LEN - hdr_len));
        if (r == -ESP_ERR_HTTP_EAGAIN) {
            if (++stall_slices >= OTA_MAX_STALL_SLICES) {
                ESP_LOGW(TAG, "OTA header read stalled");
                final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
                goto cleanup;
            }
            continue;
        }
        if (r < 0) {
            ESP_LOGW(TAG, "OTA header read error: %d", r);
            final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
            goto cleanup;
        }
        if (r == 0) {
            ESP_LOGW(TAG, "OTA body shorter than 288 bytes (got=%u)", (unsigned)hdr_len);
            final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
            goto cleanup;
        }
        stall_slices = 0;
        hdr_len += (size_t)r;
    }

    dks_ota_err_t desc_err = dks_ota_check_app_desc(
        s_hdr_buf, hdr_len, esp_app_get_description()->project_name);
    if (desc_err != DKS_OTA_OK) {
        ESP_LOGE(TAG, "OTA image header check failed (%s)", dks_ota_err_code(desc_err));
        final_err = desc_err;
        goto cleanup;
    }

    if (psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&hash_op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        ESP_LOGE(TAG, "PSA SHA-256 setup failed");
        final_err = DKS_OTA_ERR_VERIFY_FAILED;
        goto cleanup;
    }
    hash_begun = true;

    err = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        if (ota_handle != 0) {
            (void)esp_ota_abort(ota_handle);
            ota_handle = 0;
        }
        final_err = DKS_OTA_ERR_VERIFY_FAILED;
        goto cleanup;
    }
    ota_begun = true;

    if (psa_hash_update(&hash_op, s_hdr_buf, hdr_len) != PSA_SUCCESS) {
        final_err = DKS_OTA_ERR_VERIFY_FAILED;
        goto cleanup;
    }
    err = esp_ota_write(ota_handle, s_hdr_buf, hdr_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_write(hdr) failed: %s", esp_err_to_name(err));
        final_err = DKS_OTA_ERR_VERIFY_FAILED;
        goto cleanup;
    }

    uint32_t total_written = (uint32_t)hdr_len;
    dks_ota_progress_throttle_t throttle;
    dks_ota_progress_init(&throttle);
    update_progress_state(&throttle, release_id, total_written, expected_size);

    stall_slices = 0;
    while (total_written < expected_size) {
        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }
        if ((now_ms() - download_start_ms) >= OTA_MAX_DOWNLOAD_MS) {
            ESP_LOGW(TAG, "OTA total download deadline (15 min) exceeded");
            final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
            goto cleanup;
        }
        if (is_abort_requested()) {
            aborted_by_req = true;
            final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
            goto cleanup;
        }

        uint32_t remaining = expected_size - total_written;
        int to_read = (remaining > (uint32_t)sizeof(s_chunk_buf))
                          ? (int)sizeof(s_chunk_buf)
                          : (int)remaining;
        int r = esp_http_client_read(client, (char *)s_chunk_buf, to_read);
        if (r == -ESP_ERR_HTTP_EAGAIN) {
            if (++stall_slices >= OTA_MAX_STALL_SLICES) {
                ESP_LOGW(TAG, "OTA download stalled at %" PRIu32 "/%" PRIu32,
                         total_written, expected_size);
                final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
                goto cleanup;
            }
            continue;
        }
        if (r < 0) {
            ESP_LOGW(TAG, "OTA body read error: %d", r);
            final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
            goto cleanup;
        }
        if (r == 0) {
            ESP_LOGW(TAG, "OTA short body (%" PRIu32 "/%" PRIu32 ")", total_written, expected_size);
            final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
            goto cleanup;
        }
        stall_slices = 0;

        if (psa_hash_update(&hash_op, s_chunk_buf, (size_t)r) != PSA_SUCCESS) {
            final_err = DKS_OTA_ERR_VERIFY_FAILED;
            goto cleanup;
        }
        err = esp_ota_write(ota_handle, s_chunk_buf, (size_t)r);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            final_err = DKS_OTA_ERR_VERIFY_FAILED;
            goto cleanup;
        }

        total_written += (uint32_t)r;
        update_progress_state(&throttle, release_id, total_written, expected_size);
    }

    set_ota_state_str("verifying");

    /* Step 1: SHA-256 + exact byte count */
    uint8_t actual_sha[32];
    uint8_t expected_sha_bytes[32];
    size_t sha_len = 0U;
    psa_status_t pst = psa_hash_finish(&hash_op, actual_sha, sizeof(actual_sha), &sha_len);
    hash_begun = false;
    if (pst != PSA_SUCCESS || sha_len != 32U ||
        !hex_to_bytes32(expected_sha256, expected_sha_bytes) ||
        memcmp(actual_sha, expected_sha_bytes, 32U) != 0 ||
        total_written != expected_size) {
        ESP_LOGE(TAG, "OTA SHA-256 mismatch (written=%" PRIu32 "/%" PRIu32 ")",
                 total_written, expected_size);
        final_err = DKS_OTA_ERR_SHA256_MISMATCH;
        goto cleanup;
    }

    /* Step 2: esp_ota_end (image format + RSA-3072 signature when enabled) */
    if (wdt_subscribed) {
        (void)esp_task_wdt_reset();
    }
    err = esp_ota_end(ota_handle);
    ota_begun = false; /* esp_ota_end always frees handle */
    if (wdt_subscribed) {
        (void)esp_task_wdt_reset();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
        final_err = DKS_OTA_ERR_VERIFY_FAILED;
        goto cleanup;
    }

    if (is_abort_requested()) {
        aborted_by_req = true;
        final_err = DKS_OTA_ERR_DOWNLOAD_FAILED;
        goto cleanup;
    }

    /* Step 3: set boot partition */
    err = esp_ota_set_boot_partition(update_part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        final_err = DKS_OTA_ERR_VERIFY_FAILED;
        goto cleanup;
    }

    ota_ok = true;
    final_err = DKS_OTA_OK;

    dks_restart_action_t ract = dks_restart_gate_reserve(DKS_RESTART_TIMER);
    if (ract == DKS_RESTART_PROCEED || ract == DKS_RESTART_WAIT_RCT) {
        restarting = true;
    } else {
        ESP_LOGW(TAG, "Restart gate busy after OTA verify (act=%d); manual reboot required", (int)ract);
    }

cleanup:
    mbedtls_platform_zeroize(s_ota_token, sizeof(s_ota_token));
    mbedtls_platform_zeroize(s_auth_header, sizeof(s_auth_header));

    if (hash_begun) {
        (void)psa_hash_abort(&hash_op);
    }
    if (ota_begun) {
        (void)esp_ota_abort(ota_handle);
    }
    if (client != NULL) {
        (void)esp_http_client_close(client);
        (void)esp_http_client_cleanup(client);
    }

    const char *err_str = ota_ok ? NULL : (aborted_by_req ? "ota_aborted" : dks_ota_err_code(final_err));
    if (!ota_ok && err_str == NULL) {
        err_str = "ota_download_failed";
    }

    if (ota_ok && restarting) {
        set_ota_state_str("rebooting");
    }

    (void)ws_bridge_send_ota_result(release_id, ota_ok, err_str, restarting);

    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    s_active = false;
    s_abort_requested = false;
    snprintf(s_state, sizeof(s_state), "%s", (ota_ok && restarting) ? "rebooting" : "idle");
    if (!(ota_ok && restarting)) {
        s_release_id[0] = '\0';
        s_version[0] = '\0';
    }
    s_has_last_result = true;
    s_last_ok = ota_ok;
    snprintf(s_last_release_id, sizeof(s_last_release_id), "%s", release_id);
    if (err_str != NULL) {
        snprintf(s_last_error, sizeof(s_last_error), "%s", err_str);
    } else {
        s_last_error[0] = '\0';
    }
    xSemaphoreGive(s_ota_mutex);

    if (ota_ok && restarting) {
        ESP_LOGI(TAG, "OTA verified and boot partition set; restarting in 2000 ms");
        if (dks_restart_gate_commit_ms(DKS_RESTART_REASON_OTA, 2000) != ESP_OK) {
            ESP_LOGE(TAG, "dks_restart_gate_commit_ms(OTA) failed");
        }
    }

    ESP_LOGI(TAG, "ota_task stack high-water mark: %u words",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));

    if (wdt_subscribed) {
        (void)esp_task_wdt_delete(NULL);
    }
    vTaskDelete(NULL);
}

void ota_mgr_init(void)
{
    if (s_ota_mutex == NULL) {
        s_ota_mutex = xSemaphoreCreateMutex();
        configASSERT(s_ota_mutex != NULL);
    }
    bool pending = partition_is_pending_verify();
    dks_rollback_deadline_init(&s_rollback_deadline, pending, now_ms());
    s_rollback_triggered = false;
    if (pending) {
        ESP_LOGW(TAG, "Booted into ESP_OTA_IMG_PENDING_VERIFY; 30-min rollback timer armed");
    }
}

bool ota_mgr_is_active(void)
{
    if (!s_ota_mutex) {
        return false;
    }
    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    bool active = s_active || s_local.active;
    xSemaphoreGive(s_ota_mutex);
    return active;
}

static void local_set_err(char *err_out, size_t err_cap, const char *msg)
{
    if (err_out && err_cap > 0U) {
        snprintf(err_out, err_cap, "%s", msg);
    }
}

/* Caller holds s_ota_mutex. */
static void local_teardown_locked(const char *state)
{
    if (s_local.hash_begun) {
        (void)psa_hash_abort(&s_local.hash);
        s_local.hash_begun = false;
    }
    if (s_local.ota_begun) {
        (void)esp_ota_abort(s_local.handle);
        s_local.ota_begun = false;
    }
    s_local.active = false;
    s_local.handle = 0;
    s_local.part = NULL;
    s_local.hdr_len = 0U;
    s_local.written = 0U;
    s_local.total = 0U;
    mbedtls_platform_zeroize(s_local.hdr_buf, sizeof(s_local.hdr_buf));
    mbedtls_platform_zeroize(s_local.token, sizeof(s_local.token));
    mbedtls_platform_zeroize(s_local.expected_sha, sizeof(s_local.expected_sha));
    snprintf(s_state, sizeof(s_state), "%s", state);
}

esp_err_t ota_mgr_local_begin(ota_local_transport_t transport,
                              const char *board_variant, size_t total_size, const char *sha256_hex,
                              char *upload_token_out, size_t token_cap, char *err_out, size_t err_cap)
{
    local_set_err(err_out, err_cap, "");
    if (!s_ota_mutex || !upload_token_out || token_cap < OTA_MGR_LOCAL_TOKEN_HEX_LEN + 1U) {
        local_set_err(err_out, err_cap, "ota_busy");
        return ESP_ERR_INVALID_STATE;
    }
    if (ws_bridge_is_session_active()) {
        local_set_err(err_out, err_cap, "session_open");
        return ESP_ERR_INVALID_STATE;
    }
    if (usb_serial_host_txn_active() || radio_txn_is_update_mode()) {
        local_set_err(err_out, err_cap, "radio_busy");
        return ESP_ERR_INVALID_STATE;
    }
    if (dks_restart_gate_is_pending()) {
        local_set_err(err_out, err_cap, "restart_pending");
        return ESP_ERR_INVALID_STATE;
    }
    if (!board_variant || strcmp(board_variant, CONFIG_DKS_BOARD_VARIANT) != 0) {
        local_set_err(err_out, err_cap, "variant_mismatch");
        return ESP_ERR_INVALID_ARG;
    }
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    uint8_t sha[32];
    if (!sha256_hex || !hex_to_bytes32(sha256_hex, sha)) {
        local_set_err(err_out, err_cap, "invalid_sha256");
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    dks_ota_err_t can_err = dks_ota_can_start_local(
        s_active, s_local.active, partition_is_pending_verify(), total_size, part ? part->size : 0U);
    if (can_err != DKS_OTA_OK) {
        xSemaphoreGive(s_ota_mutex);
        const char *msg = (can_err == DKS_OTA_ERR_IN_PROGRESS) ? "ota_busy" : dks_ota_err_code(can_err);
        local_set_err(err_out, err_cap, msg);
        return (can_err == DKS_OTA_ERR_INVALID_SIZE) ? ESP_ERR_INVALID_ARG : ESP_ERR_INVALID_STATE;
    }
    uint8_t rnd[OTA_MGR_LOCAL_TOKEN_HEX_LEN / 2U];
    esp_fill_random(rnd, sizeof(rnd));
    for (size_t i = 0U; i < sizeof(rnd); i++) {
        snprintf(&s_local.token[i * 2U], 3U, "%02x", rnd[i]);
    }
    mbedtls_platform_zeroize(rnd, sizeof(rnd));

    s_local.ota_begun = false;
    s_local.hash_begun = false;
    s_local.transport = transport;
    s_local.handle = 0;
    s_local.part = part;
    s_local.total = total_size;
    s_local.written = 0U;
    s_local.hdr_len = 0U;
    memcpy(s_local.expected_sha, sha, sizeof(sha));
    s_local.last_activity_us = esp_timer_get_time();
    s_local.active = true;

    s_release_id[0] = '\0';
    s_version[0] = '\0';
    s_expected_size = (uint32_t)total_size;
    s_bytes_written = 0U;
    s_percent = 0U;
    snprintf(s_state, sizeof(s_state), "downloading");
    snprintf(upload_token_out, token_cap, "%s", s_local.token);
    xSemaphoreGive(s_ota_mutex);
    ESP_LOGI(TAG, "Local OTA begin: %u bytes", (unsigned)total_size);
    return ESP_OK;
}

esp_err_t ota_mgr_local_write(ota_local_transport_t transport,
                              size_t offset, const uint8_t *data, size_t len,
                              size_t *expected_offset_out, char *err_out, size_t err_cap)
{
    local_set_err(err_out, err_cap, "");
    if (!s_ota_mutex) {
        local_set_err(err_out, err_cap, "not_active");
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    if (s_local.active && s_local.transport == transport && expected_offset_out) {
        *expected_offset_out = s_local.written;
    }
    dks_ota_err_t werr = dks_ota_check_local_write(
        s_local.active,
        (dks_ota_local_transport_t)s_local.transport,
        (dks_ota_local_transport_t)transport,
        offset,
        s_local.written,
        len,
        s_local.total);
    if (werr != DKS_OTA_OK || !data) {
        if (werr == DKS_OTA_OK) {
            werr = DKS_OTA_ERR_INVALID_SIZE;
        }
        xSemaphoreGive(s_ota_mutex);
        local_set_err(err_out, err_cap, dks_ota_err_code(werr));
        return (werr == DKS_OTA_ERR_NOT_ACTIVE || werr == DKS_OTA_ERR_TRANSPORT_MISMATCH)
                   ? ESP_ERR_INVALID_STATE
                   : ESP_ERR_INVALID_ARG;
    }
    bool wdt = (esp_task_wdt_status(NULL) == ESP_OK);
    esp_err_t rc = ESP_OK;
    const char *emsg = NULL;
    if (!s_local.ota_begun) {
        size_t need = DKS_OTA_APP_DESC_MIN_LEN - s_local.hdr_len;
        size_t copy_n = len < need ? len : need;
        memcpy(s_local.hdr_buf + s_local.hdr_len, data, copy_n);
        s_local.hdr_len += copy_n;
        data += copy_n;
        len -= copy_n;
        if (s_local.hdr_len < DKS_OTA_APP_DESC_MIN_LEN) {
            s_local.written += copy_n;
            s_local.last_activity_us = esp_timer_get_time();
            s_bytes_written = (uint32_t)s_local.written;
            s_percent = dks_ota_calc_percent(s_bytes_written, (uint32_t)s_local.total);
            if (expected_offset_out) {
                *expected_offset_out = s_local.written;
            }
            xSemaphoreGive(s_ota_mutex);
            return ESP_OK;
        }
        dks_ota_err_t desc_err = dks_ota_check_app_desc(
            s_local.hdr_buf, s_local.hdr_len, esp_app_get_description()->project_name);
        if (desc_err != DKS_OTA_OK) {
            ESP_LOGE(TAG, "Local OTA header check failed (%s)", dks_ota_err_code(desc_err));
            local_teardown_locked("idle");
            xSemaphoreGive(s_ota_mutex);
            local_set_err(err_out, err_cap, dks_ota_err_code(desc_err));
            return ESP_ERR_INVALID_ARG;
        }
        psa_hash_operation_t hash_init = PSA_HASH_OPERATION_INIT;
        s_local.hash = hash_init;
        if (psa_crypto_init() != PSA_SUCCESS ||
            psa_hash_setup(&s_local.hash, PSA_ALG_SHA_256) != PSA_SUCCESS) {
            local_teardown_locked("idle");
            xSemaphoreGive(s_ota_mutex);
            local_set_err(err_out, err_cap, "hash_failed");
            return ESP_FAIL;
        }
        s_local.hash_begun = true;
        esp_ota_handle_t handle = 0;
        if (wdt) {
            (void)esp_task_wdt_reset();
        }
        esp_err_t begin_err = esp_ota_begin(s_local.part, OTA_WITH_SEQUENTIAL_WRITES, &handle);
        if (wdt) {
            (void)esp_task_wdt_reset();
        }
        if (begin_err != ESP_OK) {
            local_teardown_locked("idle");
            xSemaphoreGive(s_ota_mutex);
            local_set_err(err_out, err_cap, "ota_begin_failed");
            return ESP_FAIL;
        }
        s_local.handle = handle;
        s_local.ota_begun = true;
        if (psa_hash_update(&s_local.hash, s_local.hdr_buf, s_local.hdr_len) != PSA_SUCCESS) {
            local_teardown_locked("idle");
            xSemaphoreGive(s_ota_mutex);
            local_set_err(err_out, err_cap, "hash_failed");
            return ESP_FAIL;
        }
        if (wdt) {
            (void)esp_task_wdt_reset();
        }
        if (esp_ota_write(s_local.handle, s_local.hdr_buf, s_local.hdr_len) != ESP_OK) {
            local_teardown_locked("idle");
            xSemaphoreGive(s_ota_mutex);
            local_set_err(err_out, err_cap, "write_failed");
            return ESP_FAIL;
        }
        if (wdt) {
            (void)esp_task_wdt_reset();
        }
        s_local.written += copy_n;
    }
    if (len > 0U) {
        if (psa_hash_update(&s_local.hash, data, len) != PSA_SUCCESS) {
            rc = ESP_FAIL;
            emsg = "hash_failed";
        } else {
            if (wdt) {
                (void)esp_task_wdt_reset();
            }
            if (esp_ota_write(s_local.handle, data, len) != ESP_OK) {
                rc = ESP_FAIL;
                emsg = "write_failed";
            }
            if (wdt) {
                (void)esp_task_wdt_reset();
            }
        }
        if (rc != ESP_OK) {
            local_teardown_locked("idle");
            xSemaphoreGive(s_ota_mutex);
            local_set_err(err_out, err_cap, emsg);
            return rc;
        }
        s_local.written += len;
    }
    s_local.last_activity_us = esp_timer_get_time();
    s_bytes_written = (uint32_t)s_local.written;
    s_percent = dks_ota_calc_percent(s_bytes_written, (uint32_t)s_local.total);
    if (expected_offset_out) {
        *expected_offset_out = s_local.written;
    }
    xSemaphoreGive(s_ota_mutex);
    return ESP_OK;
}

esp_err_t ota_mgr_local_finish(ota_local_transport_t transport, char *err_out, size_t err_cap)
{
    local_set_err(err_out, err_cap, "");
    if (!s_ota_mutex) {
        local_set_err(err_out, err_cap, "not_active");
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    dks_ota_err_t ferr = dks_ota_check_local_finish(
        s_local.active,
        (dks_ota_local_transport_t)s_local.transport,
        (dks_ota_local_transport_t)transport,
        s_local.ota_begun && s_local.hdr_len >= DKS_OTA_APP_DESC_MIN_LEN,
        s_local.written,
        s_local.total);
    if (ferr == DKS_OTA_ERR_NOT_ACTIVE || ferr == DKS_OTA_ERR_TRANSPORT_MISMATCH) {
        xSemaphoreGive(s_ota_mutex);
        local_set_err(err_out, err_cap, dks_ota_err_code(ferr));
        return ESP_ERR_INVALID_STATE;
    }
    const char *emsg = NULL;
    snprintf(s_state, sizeof(s_state), "verifying");
    if (ferr != DKS_OTA_OK) {
        emsg = dks_ota_err_code(ferr);
        goto fail;
    }
    uint8_t actual[32];
    size_t actual_len = 0U;
    psa_status_t pst = psa_hash_finish(&s_local.hash, actual, sizeof(actual), &actual_len);
    s_local.hash_begun = false;
    uint8_t diff = 0U;
    for (size_t i = 0U; i < 32U; i++) {
        diff |= (uint8_t)(actual[i] ^ s_local.expected_sha[i]);
    }
    if (pst != PSA_SUCCESS || actual_len != 32U || diff != 0U) {
        emsg = "sha256_mismatch";
        goto fail;
    }
    bool wdt = (esp_task_wdt_status(NULL) == ESP_OK);
    if (wdt) {
        (void)esp_task_wdt_reset();
    }
    esp_err_t err = esp_ota_end(s_local.handle);
    s_local.ota_begun = false; /* esp_ota_end always frees the handle */
    if (wdt) {
        (void)esp_task_wdt_reset();
    }
    if (err != ESP_OK) {
        emsg = "verify_failed";
        goto fail;
    }
    dks_restart_action_t ract = dks_restart_gate_reserve(DKS_RESTART_TIMER);
    if (ract != DKS_RESTART_PROCEED && ract != DKS_RESTART_WAIT_RCT) {
        emsg = "restart_busy";
        goto fail;
    }
    if (esp_ota_set_boot_partition(s_local.part) != ESP_OK) {
        dks_restart_gate_release();
        emsg = "set_boot_failed";
        goto fail;
    }
    if (dks_restart_gate_commit_ms(DKS_RESTART_REASON_OTA, 2000U) != ESP_OK) {
        emsg = "restart_failed";
        goto fail;
    }
    local_teardown_locked("rebooting");
    xSemaphoreGive(s_ota_mutex);
    ESP_LOGI(TAG, "Local OTA complete; restarting");
    return ESP_OK;

fail:
    local_teardown_locked("idle");
    xSemaphoreGive(s_ota_mutex);
    local_set_err(err_out, err_cap, emsg);
    return ESP_FAIL;
}

void ota_mgr_local_abort(ota_local_transport_t transport)
{
    if (!s_ota_mutex) {
        return;
    }
    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    if (s_local.active && s_local.transport == transport) {
        local_teardown_locked("idle");
        ESP_LOGW(TAG, "Local OTA aborted");
    }
    xSemaphoreGive(s_ota_mutex);
}

bool ota_mgr_local_verify_token(const char *token)
{
    if (!s_ota_mutex || !token) {
        return false;
    }
    size_t n = strnlen(token, OTA_MGR_LOCAL_TOKEN_HEX_LEN + 1U);
    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    bool ok = s_local.active && s_local.transport == OTA_LOCAL_TRANSPORT_LAN &&
              n == OTA_MGR_LOCAL_TOKEN_HEX_LEN;
    if (ok) {
        uint8_t diff = 0U;
        for (size_t i = 0U; i < OTA_MGR_LOCAL_TOKEN_HEX_LEN; i++) {
            diff |= (uint8_t)((uint8_t)token[i] ^ (uint8_t)s_local.token[i]);
        }
        ok = (diff == 0U);
    }
    xSemaphoreGive(s_ota_mutex);
    return ok;
}

bool ota_mgr_local_is_active(void)
{
    if (!s_ota_mutex) {
        return false;
    }
    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    bool a = s_local.active;
    xSemaphoreGive(s_ota_mutex);
    return a;
}

bool ota_mgr_is_rollback_pending(void)
{
    return partition_is_pending_verify();
}

dks_ota_err_t ota_mgr_start(
    const char *release_id,
    const char *version,
    const char *board_variant,
    const char *sha256_hex,
    uint32_t expected_size,
    const char *ota_token,
    const char **invalid_field_out)
{
    if (invalid_field_out) {
        *invalid_field_out = NULL;
    }

    dks_ota_err_t verr = dks_ota_validate_variant(board_variant, CONFIG_DKS_BOARD_VARIANT);
    if (verr != DKS_OTA_OK) {
        if (verr == DKS_OTA_ERR_INVALID_FIELD && invalid_field_out) {
            *invalid_field_out = "boardVariant";
        }
        return verr;
    }

    if (!dks_ota_is_valid_release_id(release_id)) {
        return DKS_OTA_ERR_INVALID_RELEASE;
    }
    if (!version || version[0] == '\0') {
        if (invalid_field_out) {
            *invalid_field_out = "version";
        }
        return DKS_OTA_ERR_INVALID_FIELD;
    }
    if (!dks_ota_is_valid_sha256_hex(sha256_hex)) {
        if (invalid_field_out) {
            *invalid_field_out = "sha256";
        }
        return DKS_OTA_ERR_INVALID_FIELD;
    }
    if (!ota_token || ota_token[0] == '\0' ||
        strnlen(ota_token, sizeof(s_ota_token)) >= sizeof(s_ota_token)) {
        if (invalid_field_out) {
            *invalid_field_out = "otaToken";
        }
        return DKS_OTA_ERR_INVALID_FIELD;
    }

    const esp_partition_t *update_part = esp_ota_get_next_update_partition(NULL);
    uint32_t max_size = update_part ? update_part->size : DKS_OTA_MAX_PARTITION_SIZE;
    if (max_size > DKS_OTA_MAX_PARTITION_SIZE) {
        max_size = DKS_OTA_MAX_PARTITION_SIZE;
    }
    if (!dks_ota_is_valid_size(expected_size, max_size)) {
        if (invalid_field_out) {
            *invalid_field_out = "size";
        }
        return DKS_OTA_ERR_INVALID_FIELD;
    }

    if (!s_ota_mutex) {
        return DKS_OTA_ERR_BUSY;
    }

    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    dks_ota_guard_state_t guards = {
        .session_active = ws_bridge_is_session_active(),
        .rct_active = usb_serial_host_txn_active(),
        .stick_update_active = radio_txn_is_update_mode(),
        .ota_in_progress = s_active || s_local.active,
        .rollback_pending = partition_is_pending_verify(),
    };
    dks_ota_err_t gerr = dks_ota_check_start_guards(&guards);
    if (gerr == DKS_OTA_OK && dks_restart_gate_is_pending()) {
        gerr = DKS_OTA_ERR_BUSY;
    }
    if (gerr != DKS_OTA_OK) {
        xSemaphoreGive(s_ota_mutex);
        return gerr;
    }

    bridge_config_t cfg;
    config_store_get(&cfg);
    dks_ota_err_t uerr = dks_ota_build_url(cfg.server_url, release_id, s_ota_url, sizeof(s_ota_url));
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    if (uerr != DKS_OTA_OK) {
        if (uerr == DKS_OTA_ERR_INVALID_FIELD && invalid_field_out) {
            *invalid_field_out = "serverUrl";
        }
        xSemaphoreGive(s_ota_mutex);
        return uerr;
    }

    snprintf(s_release_id, sizeof(s_release_id), "%s", release_id);
    snprintf(s_version, sizeof(s_version), "%s", version);
    snprintf(s_expected_sha256, sizeof(s_expected_sha256), "%s", sha256_hex);
    snprintf(s_ota_token, sizeof(s_ota_token), "%s", ota_token);
    s_expected_size = expected_size;
    s_bytes_written = 0U;
    s_percent = 0U;
    s_abort_requested = false;
    s_active = true;
    snprintf(s_state, sizeof(s_state), "downloading");
    xSemaphoreGive(s_ota_mutex);

    if (xTaskCreate(ota_task, "dks_ota", OTA_TASK_STACK_BYTES, NULL, OTA_TASK_PRIO, NULL) != pdPASS) {
        xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
        s_active = false;
        s_release_id[0] = '\0';
        s_version[0] = '\0';
        snprintf(s_state, sizeof(s_state), "idle");
        mbedtls_platform_zeroize(s_ota_token, sizeof(s_ota_token));
        xSemaphoreGive(s_ota_mutex);
        return DKS_OTA_ERR_BUSY;
    }

    return DKS_OTA_OK;
}

void ota_mgr_get_status(ota_status_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!s_ota_mutex) {
        snprintf(out->state, sizeof(out->state), "idle");
        return;
    }

    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    snprintf(out->state, sizeof(out->state), "%s", s_state);
    if (s_release_id[0] != '\0') {
        out->has_release = true;
        snprintf(out->release_id, sizeof(out->release_id), "%s", s_release_id);
        snprintf(out->version, sizeof(out->version), "%s", s_version);
    }
    out->percent = s_percent;
    out->bytes_written = s_bytes_written;
    out->total_bytes = s_expected_size;
    out->has_last_result = s_has_last_result;
    out->last_ok = s_last_ok;
    snprintf(out->last_release_id, sizeof(out->last_release_id), "%s", s_last_release_id);
    snprintf(out->last_error, sizeof(out->last_error), "%s", s_last_error);
    xSemaphoreGive(s_ota_mutex);
}

dks_ota_err_t ota_mgr_abort(const char *release_id)
{
    if (!s_ota_mutex) {
        return DKS_OTA_ERR_NOT_ACTIVE;
    }
    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    bool abortable = s_active && (strcmp(s_state, "downloading") == 0);
    dks_ota_err_t err = dks_ota_check_abort(abortable, s_release_id, release_id);
    if (err == DKS_OTA_OK) {
        s_abort_requested = true;
    }
    xSemaphoreGive(s_ota_mutex);
    return err;
}

void ota_mgr_cancel_rollback_timer(void)
{
    if (!s_ota_mutex) {
        return;
    }
    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    dks_rollback_deadline_on_welcome(&s_rollback_deadline);
    xSemaphoreGive(s_ota_mutex);
}

void ota_mgr_tick_rollback(void)
{
    if (!s_ota_mutex) {
        return;
    }

    xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
    if (s_local.active &&
        (uint64_t)(esp_timer_get_time() - s_local.last_activity_us) > OTA_LOCAL_IDLE_TIMEOUT_US) {
        ESP_LOGW(TAG, "Local OTA idle timeout; aborting");
        local_teardown_locked("idle");
    }
    if (s_rollback_triggered || s_active || s_local.active) {
        xSemaphoreGive(s_ota_mutex);
        return;
    }

    dks_port_state_t port_state = DKS_PORT_FREE;
    if (usb_serial_host_txn_active() || radio_txn_is_update_mode()) {
        port_state = DKS_PORT_RCT;
    } else if (ws_bridge_is_session_active()) {
        port_state = DKS_PORT_SESSION;
    }

    bool should_rollback = false;
    (void)dks_rollback_deadline_decide(&s_rollback_deadline, now_ms(), port_state, &should_rollback);
    if (should_rollback) {
        s_rollback_triggered = true;
    }
    xSemaphoreGive(s_ota_mutex);

    if (should_rollback) {
        dks_restart_action_t act = dks_restart_gate_reserve(DKS_RESTART_TIMER);
        if (act != DKS_RESTART_PROCEED) {
            if (act == DKS_RESTART_WAIT_RCT) {
                dks_restart_gate_release();
            }
            xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
            s_rollback_triggered = false;
            xSemaphoreGive(s_ota_mutex);
            return;
        }

        ESP_LOGE(TAG, "30-min PENDING_VERIFY deadline expired without welcome; rolling back");
        ws_bridge_flush_rtc_state();
        esp_err_t err = esp_ota_mark_app_invalid_rollback_and_reboot();
        ESP_LOGE(TAG, "esp_ota_mark_app_invalid_rollback_and_reboot failed: %s", esp_err_to_name(err));
        dks_restart_gate_release();
        xSemaphoreTake(s_ota_mutex, portMAX_DELAY);
        s_rollback_triggered = false;
        xSemaphoreGive(s_ota_mutex);
    }
}

#include "c6_ota.h"

#include "sdkconfig.h"

#if defined(CONFIG_DKS_C6_AUTO_OTA) && CONFIG_DKS_C6_AUTO_OTA

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "eh_host.h"
#include "eh_host_core.h"
#include "eh_host_cp_ota.h"
#include "eh_host_sys.h"
#include "esp_attr.h"
#include "esp_hosted_host_fw_ver.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "restart_gate.h"

static const char *TAG = "c6_ota";

#define C6_OTA_RTC_MAGIC     0xC607A001u
#define C6_OTA_MAX_ATTEMPTS  2u
#define C6_OTA_CHUNK_CAP     1400u
#define C6_OTA_BOOT_WAIT_SLICES 5
#define C6_OTA_BOOT_SLICE_MS 500u
#define C6_OTA_NVS_NS        "bridge_cfg"
#define C6_OTA_NVS_KEY_SHA   "c6_cp_sha"

static bool c6_ota_nvs_sha_matches(const uint8_t sha[32])
{
    nvs_handle_t h = 0;
    if (nvs_open(C6_OTA_NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    uint8_t stored[32];
    size_t len = sizeof(stored);
    esp_err_t err = nvs_get_blob(h, C6_OTA_NVS_KEY_SHA, stored, &len);
    nvs_close(h);
    return (err == ESP_OK && len == sizeof(stored) && memcmp(stored, sha, sizeof(stored)) == 0);
}

static void c6_ota_nvs_sha_save(const uint8_t sha[32])
{
    nvs_handle_t h = 0;
    if (nvs_open(C6_OTA_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_set_blob(h, C6_OTA_NVS_KEY_SHA, sha, 32) == ESP_OK) {
        (void)nvs_commit(h);
    }
    nvs_close(h);
}

typedef struct {
    uint32_t magic;
    uint8_t attempts;
    uint8_t reserved[3];
} c6_ota_rtc_guard_t;
_Static_assert(sizeof(c6_ota_rtc_guard_t) == 8U, "c6_ota_rtc_guard_t RTC layout changed");

static RTC_NOINIT_ATTR c6_ota_rtc_guard_t s_rtc_guard;

extern const uint8_t _binary_c6_cp_fw_bin_start[];
extern const uint8_t _binary_c6_cp_fw_bin_end[];

esp_err_t c6_ota_ensure_updated(void)
{
    if (s_rtc_guard.magic != C6_OTA_RTC_MAGIC) {
        s_rtc_guard.magic = C6_OTA_RTC_MAGIC;
        s_rtc_guard.attempts = 0;
        memset(s_rtc_guard.reserved, 0, sizeof(s_rtc_guard.reserved));
    }

    int rc = eh_host_init(NULL);
    if (rc != 0) {
        ESP_LOGW(TAG, "eh_host_init failed (%d); skipping C6 auto-OTA", rc);
        return ESP_FAIL;
    }

    rc = eh_host_connect_to_slave();
    if (rc != 0) {
        ESP_LOGW(TAG, "eh_host_connect_to_slave failed (%d); skipping C6 auto-OTA", rc);
        (void)eh_host_deinit();
        return ESP_ERR_TIMEOUT;
    }

    const size_t total_size =
        (size_t)((uintptr_t)_binary_c6_cp_fw_bin_end - (uintptr_t)_binary_c6_cp_fw_bin_start);
    if (total_size == 0u) {
        ESP_LOGE(TAG, "Embedded c6_cp_fw.bin is empty");
        return ESP_ERR_INVALID_SIZE;
    }

    uint8_t fw_sha[32] = {0};
    size_t fw_sha_len = 0;
    bool have_sha = (psa_hash_compute(PSA_ALG_SHA_256,
                                      _binary_c6_cp_fw_bin_start, total_size,
                                      fw_sha, sizeof(fw_sha), &fw_sha_len) == PSA_SUCCESS &&
                     fw_sha_len == sizeof(fw_sha));

    eh_host_coprocessor_fwver_t slave_ver = {0};
    esp_err_t ver_err = eh_host_sys_get_cp_fw_version(&slave_ver);
    if (ver_err == ESP_OK) {
        if (slave_ver.major1 == ESP_HOSTED_VERSION_MAJOR_1 &&
            slave_ver.minor1 == ESP_HOSTED_VERSION_MINOR_1 &&
            (!have_sha || c6_ota_nvs_sha_matches(fw_sha))) {
            s_rtc_guard.attempts = 0;
            ESP_LOGI(TAG, "ESP32-C6 coprocessor v%" PRIu32 ".%" PRIu32 ".%" PRIu32 " matches embedded image; skipping OTA",
                     slave_ver.major1, slave_ver.minor1, slave_ver.patch1);
            return ESP_OK;
        }
        if (slave_ver.major1 > ESP_HOSTED_VERSION_MAJOR_1 ||
            (slave_ver.major1 == ESP_HOSTED_VERSION_MAJOR_1 &&
             slave_ver.minor1 > ESP_HOSTED_VERSION_MINOR_1)) {
            s_rtc_guard.attempts = 0;
            ESP_LOGW(TAG, "ESP32-C6 coprocessor v%" PRIu32 ".%" PRIu32 ".%" PRIu32
                     " is newer than host v%u.%u.%u; skipping OTA",
                     slave_ver.major1, slave_ver.minor1, slave_ver.patch1,
                     (unsigned)ESP_HOSTED_VERSION_MAJOR_1,
                     (unsigned)ESP_HOSTED_VERSION_MINOR_1,
                     (unsigned)ESP_HOSTED_VERSION_PATCH_1);
            return ESP_OK;
        }
        ESP_LOGW(TAG, "ESP32-C6 coprocessor v%" PRIu32 ".%" PRIu32 ".%" PRIu32
                 " needs embedded v%u.%u.%u update; starting SDIO OTA",
                 slave_ver.major1, slave_ver.minor1, slave_ver.patch1,
                 (unsigned)ESP_HOSTED_VERSION_MAJOR_1,
                 (unsigned)ESP_HOSTED_VERSION_MINOR_1,
                 (unsigned)ESP_HOSTED_VERSION_PATCH_1);
    } else {
        ESP_LOGW(TAG, "Could not query ESP32-C6 coprocessor version (%s); attempting SDIO OTA",
                 esp_err_to_name(ver_err));
    }

    if (s_rtc_guard.attempts >= C6_OTA_MAX_ATTEMPTS) {
        ESP_LOGE(TAG, "ESP32-C6 auto-OTA attempt limit reached; skipping");
        return ESP_ERR_INVALID_STATE;
    }
    s_rtc_guard.attempts++;

    const size_t chunk_max = (EH_HOST_CP_OTA_CHUNK_MAX > C6_OTA_CHUNK_CAP)
        ? C6_OTA_CHUNK_CAP
        : (size_t)EH_HOST_CP_OTA_CHUNK_MAX;

    ESP_LOGI(TAG, "Starting ESP32-C6 coprocessor OTA (%zu bytes, attempt %u/%u)",
             total_size, (unsigned)s_rtc_guard.attempts, (unsigned)C6_OTA_MAX_ATTEMPTS);

    esp_err_t err = eh_host_cp_ota_begin();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "eh_host_cp_ota_begin failed: %s", esp_err_to_name(err));
        return err;
    }

    size_t offset = 0;
    unsigned next_pct = 10u;
    const bool wdt_subscribed = (esp_task_wdt_status(NULL) == ESP_OK);
    while (offset < total_size) {
        size_t remain = total_size - offset;
        size_t n = (remain > chunk_max) ? chunk_max : remain;
        err = eh_host_cp_ota_write(_binary_c6_cp_fw_bin_start + offset, (uint32_t)n);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "eh_host_cp_ota_write failed at offset %zu/%zu: %s",
                     offset, total_size, esp_err_to_name(err));
            (void)eh_host_cp_ota_end();
            return err;
        }
        offset += n;
        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }

        unsigned pct = (unsigned)((offset * 100ULL) / total_size);
        if (pct >= next_pct) {
            ESP_LOGI(TAG, "ESP32-C6 OTA progress: %u%% (%zu/%zu bytes)",
                     pct, offset, total_size);
            while (next_pct <= pct) {
                next_pct += 10u;
            }
        }
    }

    err = eh_host_cp_ota_end();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "eh_host_cp_ota_end failed: %s", esp_err_to_name(err));
        return err;
    }

    if (ver_err == ESP_OK &&
        (slave_ver.major1 > 2u || (slave_ver.major1 == 2u && slave_ver.minor1 > 5u))) {
        err = eh_host_cp_ota_activate();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "eh_host_cp_ota_activate failed: %s", esp_err_to_name(err));
            return err;
        }
        ESP_LOGI(TAG, "ESP32-C6 new firmware activated");
    } else {
        ESP_LOGI(TAG, "ESP32-C6 activate skipped (slave version < 2.6.0 or unknown)");
    }

    if (have_sha) {
        c6_ota_nvs_sha_save(fw_sha);
    }
    (void)eh_host_deinit();

    ESP_LOGW(TAG, "Waiting 2500 ms for ESP32-C6 pending-verify boot before host restart...");
    for (int i = 0; i < C6_OTA_BOOT_WAIT_SLICES; i++) {
        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }
        vTaskDelay(pdMS_TO_TICKS(C6_OTA_BOOT_SLICE_MS));
    }

    return dks_restart(DKS_RESTART_REASON_OTA, DKS_RESTART_LOCAL_RESET);
}

#endif /* CONFIG_DKS_C6_AUTO_OTA */

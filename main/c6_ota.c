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
#include "esp_ota_ops.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "restart_gate.h"

static const char *TAG = "c6_ota";

#define C6_OTA_RTC_MAGIC     0xC607A001u
#define C6_OTA_MAX_ATTEMPTS  2u
#define C6_OTA_CHUNK_CAP     1400u
#define C6_OTA_BOOT_WAIT_SLICES 5
#define C6_OTA_BOOT_SLICE_MS 500u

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

    eh_host_coprocessor_fwver_t slave_ver = {0};
    esp_err_t ver_err = eh_host_sys_get_cp_fw_version(&slave_ver);
    if (ver_err == ESP_OK) {
        if (slave_ver.major1 == ESP_HOSTED_VERSION_MAJOR_1 &&
            slave_ver.minor1 == ESP_HOSTED_VERSION_MINOR_1 &&
            slave_ver.patch1 == ESP_HOSTED_VERSION_PATCH_1) {
            s_rtc_guard.attempts = 0;
            ESP_LOGI(TAG, "ESP32-C6 coprocessor v%" PRIu32 ".%" PRIu32 ".%" PRIu32 " matches host; skipping OTA",
                     slave_ver.major1, slave_ver.minor1, slave_ver.patch1);
            return ESP_OK;
        }
        if (slave_ver.major1 > ESP_HOSTED_VERSION_MAJOR_1 ||
            (slave_ver.major1 == ESP_HOSTED_VERSION_MAJOR_1 &&
             (slave_ver.minor1 > ESP_HOSTED_VERSION_MINOR_1 ||
              (slave_ver.minor1 == ESP_HOSTED_VERSION_MINOR_1 &&
               slave_ver.patch1 > ESP_HOSTED_VERSION_PATCH_1)))) {
            s_rtc_guard.attempts = 0;
            ESP_LOGW(TAG, "ESP32-C6 coprocessor v%" PRIu32 ".%" PRIu32 ".%" PRIu32
                     " is newer than host v%u.%u.%u; skipping OTA",
                     slave_ver.major1, slave_ver.minor1, slave_ver.patch1,
                     (unsigned)ESP_HOSTED_VERSION_MAJOR_1,
                     (unsigned)ESP_HOSTED_VERSION_MINOR_1,
                     (unsigned)ESP_HOSTED_VERSION_PATCH_1);
            return ESP_OK;
        }
        /* Never reboot the P4 for a C6 SDIO OTA while the P4 itself is PENDING_VERIFY:
         * rebooting before ws_link's welcome marks the P4 app valid causes the bootloader
         * to immediately roll the P4 back to the previous OTA slot! */
        const esp_partition_t *running = esp_ota_get_running_partition();
        esp_ota_img_states_t ota_state = ESP_OTA_IMG_VALID;
        if (running != NULL &&
            esp_ota_get_state_partition(running, &ota_state) == ESP_OK &&
            ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
            ESP_LOGW(TAG, "P4 app is PENDING_VERIFY; deferring ESP32-C6 OTA until after host OTA is confirmed");
            return ESP_OK;
        }
        ESP_LOGW(TAG, "ESP32-C6 coprocessor v%" PRIu32 ".%" PRIu32 ".%" PRIu32
                 " needs embedded v%u.%u.%u update; starting SDIO OTA",
                 slave_ver.major1, slave_ver.minor1, slave_ver.patch1,
                 (unsigned)ESP_HOSTED_VERSION_MAJOR_1,
                 (unsigned)ESP_HOSTED_VERSION_MINOR_1,
                 (unsigned)ESP_HOSTED_VERSION_PATCH_1);
    } else {
        const esp_partition_t *running = esp_ota_get_running_partition();
        esp_ota_img_states_t ota_state = ESP_OTA_IMG_VALID;
        if (running != NULL &&
            esp_ota_get_state_partition(running, &ota_state) == ESP_OK &&
            ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
            ESP_LOGW(TAG, "P4 app is PENDING_VERIFY and C6 version query failed (%s); deferring C6 OTA",
                     esp_err_to_name(ver_err));
            return ESP_OK;
        }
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

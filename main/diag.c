#include "diag.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "device_identity.h"
#include "esp_core_dump.h"
#include "esp_efuse.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "diag";

static SemaphoreHandle_t s_diag_mutex = NULL;
static diag_crash_summary_t s_crash = {0};
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
static bool s_crash_erase_pending = false;
#endif

void diag_init(void)
{
    if (s_diag_mutex == NULL) {
        s_diag_mutex = xSemaphoreCreateMutex();
        configASSERT(s_diag_mutex != NULL);
    }

#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    if (esp_core_dump_image_check() != ESP_OK) {
        return;
    }

    esp_core_dump_summary_t *summary = (esp_core_dump_summary_t *)malloc(sizeof(esp_core_dump_summary_t));
    if (!summary) {
        ESP_LOGW(TAG, "No memory to read core dump summary");
        return;
    }

    if (esp_core_dump_get_summary(summary) == ESP_OK) {
        if (s_diag_mutex) {
            xSemaphoreTake(s_diag_mutex, portMAX_DELAY);
        }
        memset(&s_crash, 0, sizeof(s_crash));
        s_crash.has_crash = true;
        strncpy(s_crash.exc_task, summary->exc_task, sizeof(s_crash.exc_task) - 1);
        s_crash.exc_task[sizeof(s_crash.exc_task) - 1] = '\0';
        s_crash.exc_pc = summary->exc_pc;
#if CONFIG_IDF_TARGET_ARCH_RISCV
        s_crash.ex_cause = summary->ex_info.mcause;
#endif
        size_t sha_len = sizeof(s_crash.app_elf_sha256);
        if (sha_len > sizeof(summary->app_elf_sha256)) {
            sha_len = sizeof(summary->app_elf_sha256);
        }
        memcpy(s_crash.app_elf_sha256, summary->app_elf_sha256, sha_len);
        s_crash.app_elf_sha256[sizeof(s_crash.app_elf_sha256) - 1] = '\0';

        ESP_LOGW(TAG,
                 "Previous crash core dump found: task=%s pc=0x%08" PRIx32 " mcause=0x%08" PRIx32 " sha=%s",
                 s_crash.exc_task, s_crash.exc_pc, s_crash.ex_cause, s_crash.app_elf_sha256);

        if (s_diag_mutex) {
            xSemaphoreGive(s_diag_mutex);
        }
    } else {
        ESP_LOGW(TAG, "Core dump present but esp_core_dump_get_summary failed");
    }

    free(summary);
#endif
}

bool diag_get_crash_summary(diag_crash_summary_t *out, bool consume)
{
    if (s_diag_mutex) {
        xSemaphoreTake(s_diag_mutex, portMAX_DELAY);
    }

    bool had_crash = s_crash.has_crash;
    if (had_crash && out != NULL) {
        *out = s_crash;
    }

    if (had_crash && consume) {
        s_crash.has_crash = false;
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
        s_crash_erase_pending = true;
#endif
    }

    if (s_diag_mutex) {
        xSemaphoreGive(s_diag_mutex);
    }
    return had_crash;
}

void diag_poll_pending_erase(void)
{
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    bool should_erase = false;
    if (s_diag_mutex) {
        xSemaphoreTake(s_diag_mutex, portMAX_DELAY);
    }
    if (s_crash_erase_pending) {
        s_crash_erase_pending = false;
        should_erase = true;
    }
    if (s_diag_mutex) {
        xSemaphoreGive(s_diag_mutex);
    }

    if (should_erase) {
        esp_err_t err = esp_core_dump_image_erase();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "esp_core_dump_image_erase failed: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "Erased reported core dump from flash");
        }
    }
#endif
}

size_t diag_stack_report(diag_task_hwm_t *out, size_t max_entries)
{
    if (!out || max_entries == 0) {
        return 0;
    }

    static const char *const k_task_names[] = {
        /* Application tasks */
        "main",
        "supervisor",
        "ws_supervisor",
        "ws_serial_writer",
        "ws_serial_reader",
        "ws_text_tx",
        "dks_admin",
        "console",
        "prov_mgr",
        "usb_cdc_mgr",
        "usb_host_lib",
        "ext_led",
        "syslog_sink",
        /* System tasks */
        "sys_evt",
        "esp_timer",
        "tcpip",
        "emac_rx",
        "httpd",
        "USB-CDC",
        "mdns",
#ifdef CONFIG_DKS_ENABLE_WIRELESS
        "nimble_host",
        "sdio_read",
        "sdio_write",
        "sdio_rx_buf",
        "sdio_process_rx",
#endif
    };

    size_t count = 0;
    for (size_t i = 0; i < sizeof(k_task_names) / sizeof(k_task_names[0]) && count < max_entries; i++) {
        /* FreeRTOS xTaskGetHandle() asserts strlen(name) < configMAX_TASK_NAME_LEN
         * and xTaskCreate() truncates TCB names to configMAX_TASK_NAME_LEN - 1 bytes. */
        char query[configMAX_TASK_NAME_LEN];
        snprintf(query, sizeof(query), "%s", k_task_names[i]);
        TaskHandle_t handle = xTaskGetHandle(query);
        if (handle == NULL) {
            continue;
        }
        out[count].name = k_task_names[i];
        out[count].high_water_mark_bytes = (uint32_t)uxTaskGetStackHighWaterMark(handle);
        count++;
    }
    return count;
}

void diag_heap(diag_heap_info_t *out)
{
    if (!out) {
        return;
    }
    out->internal_free_bytes = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    out->internal_min_free_bytes = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    out->spiram_free_bytes = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    out->spiram_min_free_bytes = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
}

const char *diag_reset_reason(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:
        return "poweron";
    case ESP_RST_EXT:
        return "ext";
    case ESP_RST_SW:
        return "sw";
    case ESP_RST_PANIC:
        return "panic";
    case ESP_RST_INT_WDT:
        return "int_wdt";
    case ESP_RST_TASK_WDT:
        return "task_wdt";
    case ESP_RST_WDT:
        return "wdt";
    case ESP_RST_DEEPSLEEP:
        return "deepsleep";
    case ESP_RST_BROWNOUT:
        return "brownout";
    case ESP_RST_SDIO:
        return "sdio";
    case ESP_RST_USB:
        return "usb";
    case ESP_RST_JTAG:
        return "jtag";
    case ESP_RST_EFUSE:
        return "efuse";
    case ESP_RST_PWR_GLITCH:
        return "pwr_glitch";
    case ESP_RST_CPU_LOCKUP:
        return "cpu_lockup";
    default:
        return "unknown";
    }
}

void diag_security_summary(diag_security_t *out)
{
    if (!out) {
        return;
    }
    bool flash_enc = esp_efuse_is_flash_encryption_enabled();
    out->key_source = device_identity_get_key_source();
    out->flash_encryption_enabled = flash_enc;
    out->nvs_encrypted = flash_enc;
}

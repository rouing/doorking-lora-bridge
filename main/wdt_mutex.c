#include "wdt_mutex.h"

#include "esp_log.h"
#include "esp_task_wdt.h"

static const char *TAG = "wdt_mutex";

#define WDT_MUTEX_SLICE_MS 1000U

bool wdt_mutex_take_for(SemaphoreHandle_t m, unsigned slices, const char *name)
{
    if (!m) {
        return false;
    }
    const char *label = name ? name : "mutex";
    for (unsigned i = 0; i < slices; i++) {
        if (xSemaphoreTake(m, pdMS_TO_TICKS(WDT_MUTEX_SLICE_MS)) == pdTRUE) {
            return true;
        }
        if (esp_task_wdt_status(NULL) == ESP_OK) {
            (void)esp_task_wdt_reset();
        }
        if ((i + 1U) < slices && ((i + 1U) % 5U) == 0U) {
            ESP_LOGW(TAG, "%s contended >%u s; retrying", label, i + 1U);
        }
    }
    ESP_LOGE(TAG, "%s timed out after %u s", label, slices);
    return false;
}

void wdt_mutex_take(SemaphoreHandle_t m, const char *name)
{
    if (!m) {
        return;
    }
    if (wdt_mutex_take_for(m, WDT_MUTEX_DEFAULT_SLICES, name)) {
        return;
    }
    ESP_LOGE(TAG, "%s still held; blocking without TWDT feed", name ? name : "mutex");
    (void)xSemaphoreTake(m, portMAX_DELAY);
}

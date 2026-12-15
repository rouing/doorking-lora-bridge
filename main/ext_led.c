#include "ext_led.h"

#include "sdkconfig.h"

#if CONFIG_DKS_EXT_LED_GPIO >= 0

#include <stdbool.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ota_mgr.h"
#include "prov_mgr.h"
#include "radio_txn.h"
#include "ws_bridge.h"

static const char *TAG = "ext_led";

static TaskHandle_t s_led_task = NULL;

static void ext_led_status_task(void *arg)
{
    (void)arg;

    const gpio_config_t led_cfg = {
        .pin_bit_mask = (1ULL << CONFIG_DKS_EXT_LED_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&led_cfg) != ESP_OK) {
        vTaskDelete(NULL);
        return;
    }

    bool state = false;
    while (true) {
        if (prov_mgr_is_identifying()) {
            state = !state;
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, state ? 1 : 0);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            continue;
        }

        if (ota_mgr_is_active()) {
            state = !state;
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, state ? 1 : 0);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(150));
            continue;
        }

        if (radio_txn_get_state() == DKS_RADIO_UNKNOWN) {
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, 1);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, 0);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, 1);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, 0);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(700));
            continue;
        }

        ws_bridge_status_t ws;
        ws_bridge_get_status(&ws);
        if (ws.connected && ws.authenticated) {
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, 1);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
        } else {
            state = !state;
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, state ? 1 : 0);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
        }
    }
}

void ext_led_start(void)
{
    if (s_led_task == NULL) {
        if (xTaskCreate(ext_led_status_task, "ext_led", 3072, NULL, 3, &s_led_task) != pdPASS) {
            s_led_task = NULL;
            ESP_LOGW(TAG, "failed to create ext_led task");
        }
    }
}

void ext_led_blink_new_id(void)
{
    const gpio_config_t id_led_cfg = {
        .pin_bit_mask = (1ULL << CONFIG_DKS_EXT_LED_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&id_led_cfg) == ESP_OK) {
        for (int i = 0; i < 3; i++) {
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(100));
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, 0);
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
}

#endif

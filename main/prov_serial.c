#include "prov_serial.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "prov_mgr.h"

static const char *TAG = "prov_serial";

#define PROV_SERIAL_UART      UART_NUM_0
#define PROV_SERIAL_LINE_MAX  2048
#define PROV_SERIAL_RESP_MAX  1024

static void prov_serial_task(void *arg)
{
    (void)arg;

    static char line[PROV_SERIAL_LINE_MAX];
    static char resp[PROV_SERIAL_RESP_MAX];
    size_t line_len = 0;
    bool overflow = false;

    bool wdt_subscribed = (esp_task_wdt_add(NULL) == ESP_OK);

    while (true) {
        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }
        uint8_t chunk[64];
        int n = uart_read_bytes(PROV_SERIAL_UART, chunk, sizeof(chunk), pdMS_TO_TICKS(100));
        if (n <= 0) {
            continue;
        }

        for (int i = 0; i < n; i++) {
            char c = (char)chunk[i];
            if (c == '\r') {
                continue;
            }
            if (c == '\n') {
                if (overflow) {
                    const char *err_msg = "{\"ok\":false,\"error\":\"request_too_large\"}\n";
                    (void)uart_write_bytes(PROV_SERIAL_UART, err_msg, strlen(err_msg));
                } else if (line_len > 0) {
                    line[line_len] = '\0';
                    const char *p = line;
                    while (*p == ' ' || *p == '\t') {
                        p++;
                    }
                    if (*p == '{') {
                        if (prov_mgr_handle_json(PROV_CARRIER_UART, p, resp, sizeof(resp) - 2) != ESP_OK) {
                            snprintf(resp, sizeof(resp) - 2, "{\"ok\":false,\"error\":\"internal_error\"}");
                        }
                        size_t rlen = strlen(resp);
                        resp[rlen++] = '\n';
                        (void)uart_write_bytes(PROV_SERIAL_UART, resp, rlen);
                    }
                }
                line_len = 0;
                overflow = false;
            } else {
                if (line_len + 1 < sizeof(line)) {
                    line[line_len++] = c;
                } else {
                    overflow = true;
                }
            }
        }
    }
}

esp_err_t prov_serial_init(void)
{
    if (!uart_is_driver_installed(PROV_SERIAL_UART)) {
        esp_err_t err = uart_driver_install(PROV_SERIAL_UART, 2048, 0, 0, NULL, 0);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "uart_driver_install(UART0) failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    if (xTaskCreate(prov_serial_task, "prov_serial", 8192, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Serial NDJSON provisioning carrier ready on UART0");
    return ESP_OK;
}

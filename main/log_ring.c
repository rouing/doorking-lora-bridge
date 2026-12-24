#include "log_ring.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "dks_log_page.h"
#include "dks_syslog_fmt.h"
#include "syslog_sink.h"
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define LOG_LINE_BUF_SIZE 512

static uint8_t *s_buf = NULL;
static dks_log_ring_t s_ring = {0};
static SemaphoreHandle_t s_mutex = NULL;
static SemaphoreHandle_t s_out_mutex = NULL;
static vprintf_like_t s_orig_vprintf = NULL;
static portMUX_TYPE s_drop_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_dropped_lines = 0;
static bool s_uart_enabled = true;
static bool s_dialog_active = false;
static uint32_t s_held_lines = 0;
static char s_fmt_buf[LOG_LINE_BUF_SIZE]; /* guarded by s_mutex */

static void ring_append_locked(const char *data, size_t len)
{
    if (!s_buf || !data || len == 0) {
        return;
    }
    dks_log_ring_append(&s_ring, (const uint8_t *)data, len);
}

static int log_ring_vprintf(const char *fmt, va_list args)
{
    va_list copy;
    va_copy(copy, args);

    int ret = 0;
    bool uart_ok = true;
    bool dialog = false;
    portENTER_CRITICAL(&s_drop_lock);
    uart_ok = s_uart_enabled;
    dialog = s_dialog_active;
    if (dialog) {
        s_held_lines++;
    }
    portEXIT_CRITICAL(&s_drop_lock);

    if (uart_ok && !dialog) {
        if (s_out_mutex != NULL && !xPortInIsrContext()) {
            if (xSemaphoreTake(s_out_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
                ret = s_orig_vprintf ? s_orig_vprintf(fmt, args) : vprintf(fmt, args);
                xSemaphoreGive(s_out_mutex);
            } else {
                portENTER_CRITICAL(&s_drop_lock);
                s_dropped_lines++;
                portEXIT_CRITICAL(&s_drop_lock);
            }
        } else {
            ret = s_orig_vprintf ? s_orig_vprintf(fmt, args) : vprintf(fmt, args);
        }
    }

    if (s_buf != NULL && s_mutex != NULL && !xPortInIsrContext()) {
        /* Shared format buffer lives in .bss (guarded by s_mutex) so every
         * ESP_LOG caller does not burn 512 B of its own stack. vsnprintf and
         * syslog_sink_enqueue never log, so no recursion into this function. */
        if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            int n = vsnprintf(s_fmt_buf, sizeof(s_fmt_buf), fmt, copy);
            if (n > 0) {
                size_t len = ((size_t)n >= sizeof(s_fmt_buf)) ? (sizeof(s_fmt_buf) - 1) : (size_t)n;
                ring_append_locked(s_fmt_buf, len);
                s_fmt_buf[len] = '\0';
                /* Non-blocking (0-tick) and copies the line; sink never logs. */
                syslog_sink_enqueue(dks_syslog_severity_from_esp_line(s_fmt_buf), s_fmt_buf);
            }
            xSemaphoreGive(s_mutex);
        } else {
            portENTER_CRITICAL(&s_drop_lock);
            s_dropped_lines++;
            portEXIT_CRITICAL(&s_drop_lock);
        }
    }

    va_end(copy);
    return ret;
}

esp_err_t log_ring_init(void)
{
    if (s_buf != NULL) {
        return ESP_OK;
    }

    s_mutex = xSemaphoreCreateMutex();
    s_out_mutex = xSemaphoreCreateMutex();
    if (!s_mutex || !s_out_mutex) {
        if (s_mutex) {
            vSemaphoreDelete(s_mutex);
            s_mutex = NULL;
        }
        if (s_out_mutex) {
            vSemaphoreDelete(s_out_mutex);
            s_out_mutex = NULL;
        }
        return ESP_ERR_NO_MEM;
    }

    s_buf = (uint8_t *)heap_caps_malloc(LOG_RING_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_buf) {
        s_buf = (uint8_t *)heap_caps_malloc(LOG_RING_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (!s_buf) {
        vSemaphoreDelete(s_mutex);
        vSemaphoreDelete(s_out_mutex);
        s_mutex = NULL;
        s_out_mutex = NULL;
        return ESP_ERR_NO_MEM;
    }

    dks_log_ring_init(&s_ring, s_buf, LOG_RING_SIZE);
    s_orig_vprintf = esp_log_set_vprintf(log_ring_vprintf);
    return ESP_OK;
}

size_t log_ring_read_since(uint32_t since, char *out, size_t max_bytes, uint32_t *out_next, bool *out_lost)
{
    if (!out) {
        if (out_next) {
            *out_next = 0;
        }
        if (out_lost) {
            *out_lost = false;
        }
        return 0;
    }
    if (!s_buf || !s_mutex) {
        out[0] = '\0';
        if (out_next) {
            *out_next = 0;
        }
        if (out_lost) {
            *out_lost = false;
        }
        return 0;
    }

    size_t copied = 0;
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) == pdTRUE) {
        copied = dks_log_ring_read_since(&s_ring, since, out, max_bytes, out_next, out_lost);
        xSemaphoreGive(s_mutex);
    } else {
        out[0] = '\0';
        if (out_next) {
            *out_next = 0;
        }
        if (out_lost) {
            *out_lost = false;
        }
    }
    return copied;
}

uint32_t log_ring_get_dropped_count(void)
{
    portENTER_CRITICAL(&s_drop_lock);
    uint32_t dropped = s_dropped_lines;
    portEXIT_CRITICAL(&s_drop_lock);
    return dropped;
}

void log_ring_set_uart_enabled(bool enabled)
{
    portENTER_CRITICAL(&s_drop_lock);
    s_uart_enabled = enabled;
    portEXIT_CRITICAL(&s_drop_lock);
}

uint32_t log_ring_set_dialog_active(bool active)
{
    uint32_t held = 0;
    portENTER_CRITICAL(&s_drop_lock);
    if (active) {
        s_dialog_active = true;
        s_held_lines = 0;
    } else {
        s_dialog_active = false;
        held = s_held_lines;
        s_held_lines = 0;
    }
    portEXIT_CRITICAL(&s_drop_lock);
    return held;
}

void log_ring_write_console(const char *str)
{
    if (!str || str[0] == '\0') {
        return;
    }
    size_t len = strlen(str);
    bool locked = false;
    if (s_out_mutex != NULL) {
        if (xSemaphoreTake(s_out_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
            portENTER_CRITICAL(&s_drop_lock);
            s_dropped_lines++;
            portEXIT_CRITICAL(&s_drop_lock);
            return;
        }
        locked = true;
    }
    if (uart_is_driver_installed(UART_NUM_0)) {
        (void)uart_write_bytes(UART_NUM_0, str, len);
    } else {
        fwrite(str, 1, len, stdout);
        fflush(stdout);
    }
    if (locked) {
        xSemaphoreGive(s_out_mutex);
    }
}

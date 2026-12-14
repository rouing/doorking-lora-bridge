#include "log_ring.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define LOG_LINE_BUF_SIZE 512

static char *s_buf = NULL;
static size_t s_head = 0;
static size_t s_count = 0;
static SemaphoreHandle_t s_mutex = NULL;
static vprintf_like_t s_orig_vprintf = NULL;
static portMUX_TYPE s_drop_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_dropped_lines = 0;

static void ring_append_locked(const char *data, size_t len)
{
    if (!s_buf || !data || len == 0) {
        return;
    }

    if (len >= LOG_RING_SIZE) {
        memcpy(s_buf, data + (len - LOG_RING_SIZE), LOG_RING_SIZE);
        s_head = 0;
        s_count = LOG_RING_SIZE;
        return;
    }

    size_t first = LOG_RING_SIZE - s_head;
    if (first > len) {
        first = len;
    }
    memcpy(s_buf + s_head, data, first);

    size_t second = len - first;
    if (second > 0) {
        memcpy(s_buf, data + first, second);
    }

    s_head = (s_head + len) % LOG_RING_SIZE;
    s_count += len;
    if (s_count > LOG_RING_SIZE) {
        s_count = LOG_RING_SIZE;
    }
}

static int log_ring_vprintf(const char *fmt, va_list args)
{
    va_list copy;
    va_copy(copy, args);

    int ret = s_orig_vprintf ? s_orig_vprintf(fmt, args) : vprintf(fmt, args);

    if (s_buf != NULL && s_mutex != NULL && !xPortInIsrContext()) {
        char line[LOG_LINE_BUF_SIZE];
        int n = vsnprintf(line, sizeof(line), fmt, copy);
        if (n > 0) {
            size_t len = ((size_t)n >= sizeof(line)) ? (sizeof(line) - 1) : (size_t)n;
            if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
                ring_append_locked(line, len);
                xSemaphoreGive(s_mutex);
            } else {
                portENTER_CRITICAL(&s_drop_lock);
                s_dropped_lines++;
                portEXIT_CRITICAL(&s_drop_lock);
            }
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
    if (!s_mutex) {
        return ESP_ERR_NO_MEM;
    }

    s_buf = (char *)heap_caps_malloc(LOG_RING_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_buf) {
        s_buf = (char *)heap_caps_malloc(LOG_RING_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (!s_buf) {
        vSemaphoreDelete(s_mutex);
        s_mutex = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_head = 0;
    s_count = 0;
    s_orig_vprintf = esp_log_set_vprintf(log_ring_vprintf);
    return ESP_OK;
}

size_t log_ring_read(char *out, size_t max_len)
{
    if (!out || max_len == 0) {
        return 0;
    }
    if (!s_buf || !s_mutex) {
        out[0] = '\0';
        return 0;
    }

    size_t copied = 0;
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) == pdTRUE) {
        if (s_count > 0 && max_len > 1) {
            size_t max_bytes = max_len - 1;
            size_t oldest = (s_head + LOG_RING_SIZE - s_count) % LOG_RING_SIZE;
            size_t skip = (s_count > max_bytes) ? (s_count - max_bytes) : 0;
            size_t to_copy = s_count - skip;
            size_t start = (oldest + skip) % LOG_RING_SIZE;

            size_t first = LOG_RING_SIZE - start;
            if (first > to_copy) {
                first = to_copy;
            }
            memcpy(out, s_buf + start, first);

            size_t second = to_copy - first;
            if (second > 0) {
                memcpy(out + first, s_buf, second);
            }
            copied = to_copy;
        }
        out[copied] = '\0';
        xSemaphoreGive(s_mutex);
    } else {
        out[0] = '\0';
    }
    return copied;
}

void log_ring_clear(void)
{
    if (!s_buf || !s_mutex) {
        return;
    }
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) == pdTRUE) {
        s_head = 0;
        s_count = 0;
        xSemaphoreGive(s_mutex);
    }
}

uint32_t log_ring_get_dropped_count(void)
{
    portENTER_CRITICAL(&s_drop_lock);
    uint32_t dropped = s_dropped_lines;
    portEXIT_CRITICAL(&s_drop_lock);
    return dropped;
}

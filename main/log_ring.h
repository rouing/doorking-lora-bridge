#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LOG_RING_SIZE (16 * 1024)

esp_err_t log_ring_init(void);
size_t log_ring_read(char *out, size_t max_len);
size_t log_ring_read_since(uint32_t since, char *out, size_t max_bytes, uint32_t *out_next, bool *out_lost);
void log_ring_clear(void);
uint32_t log_ring_get_dropped_count(void);

void log_ring_set_uart_enabled(bool enabled);
bool log_ring_get_uart_enabled(void);
uint32_t log_ring_set_dialog_active(bool active);
void log_ring_write_console(const char *str);

#ifdef __cplusplus
}
#endif

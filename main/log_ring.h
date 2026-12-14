#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LOG_RING_SIZE (16 * 1024)

esp_err_t log_ring_init(void);
size_t log_ring_read(char *out, size_t max_len);
void log_ring_clear(void);
uint32_t log_ring_get_dropped_count(void);

#ifdef __cplusplus
}
#endif

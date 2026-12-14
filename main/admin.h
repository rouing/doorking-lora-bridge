#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t admin_init(void);

/*
 * Non-blocking hand-over from the WS receive path (AD-28).
 * If !is_registered, immediately queues a not_registered admin_result.
 * If another admin request is in flight, immediately queues a busy admin_result.
 * Otherwise copies the request into the single static slot and wakes dks_admin.
 */
bool admin_submit(const char *json, size_t len, bool is_registered);

#ifdef __cplusplus
}
#endif

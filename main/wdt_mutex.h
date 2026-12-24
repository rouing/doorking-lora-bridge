#pragma once

#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WDT_MUTEX_DEFAULT_SLICES 15U

/* Bounded take in 1 s slices, feeding TWDT only when the calling task is subscribed.
 * Returns false if m is NULL or the slice budget is exhausted. */
bool wdt_mutex_take_for(SemaphoreHandle_t m, unsigned slices, const char *name);

/* Tries WDT_MUTEX_DEFAULT_SLICES (15 s) via wdt_mutex_take_for(), then logs an
 * error and blocks indefinitely without feeding TWDT so a real deadlock triggers
 * watchdog recovery. */
void wdt_mutex_take(SemaphoreHandle_t m, const char *name);

#ifdef __cplusplus
}
#endif

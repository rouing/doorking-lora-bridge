#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Check the onboard ESP32-C6 coprocessor firmware version over SDIO and,
 * if outdated or unknown, stream the embedded esp-hosted coprocessor image
 * over SDIO, activate it, and reboot cleanly via dks_restart().
 */
esp_err_t c6_ota_ensure_updated(void);

#ifdef __cplusplus
}
#endif

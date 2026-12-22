#pragma once

#include "esp_err.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(CONFIG_DKS_C6_AUTO_OTA) && CONFIG_DKS_C6_AUTO_OTA
/**
 * Check the onboard ESP32-C6 coprocessor firmware version over SDIO and,
 * if outdated or unknown, stream the embedded esp-hosted coprocessor image
 * over SDIO, activate it, and reboot cleanly via dks_restart().
 */
esp_err_t c6_ota_ensure_updated(void);
#else
static inline esp_err_t c6_ota_ensure_updated(void)
{
    return ESP_OK;
}
#endif

#ifdef __cplusplus
}
#endif

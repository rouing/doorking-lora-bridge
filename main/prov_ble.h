#pragma once

#include <stdbool.h>
#include "sdkconfig.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef CONFIG_DKS_ENABLE_WIRELESS
esp_err_t prov_ble_init(void);
esp_err_t prov_ble_start(void);
void prov_ble_stop(void);
bool prov_ble_is_running(void);
#else
static inline esp_err_t prov_ble_init(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

static inline esp_err_t prov_ble_start(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

static inline void prov_ble_stop(void)
{
}

static inline bool prov_ble_is_running(void)
{
    return false;
}
#endif

#ifdef __cplusplus
}
#endif

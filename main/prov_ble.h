#pragma once

#include "sdkconfig.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef CONFIG_DKS_ENABLE_WIRELESS
esp_err_t prov_ble_init(void);
esp_err_t prov_ble_start(void);
void prov_ble_stop(void);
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
#endif

#ifdef __cplusplus
}
#endif

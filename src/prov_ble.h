#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t prov_ble_start(void);
void prov_ble_stop(void);

#ifdef __cplusplus
}
#endif

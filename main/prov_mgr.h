#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PROV_CARRIER_BLE = 0,
    PROV_CARRIER_LAN,
    PROV_CARRIER_LAN_SEC2,
    PROV_CARRIER_BLE_SEC2,
    PROV_CARRIER_UART,
} prov_carrier_t;

esp_err_t prov_mgr_init(void);

void prov_mgr_trigger_identify(void);
void prov_mgr_trigger_identify_s(uint32_t seconds);
bool prov_mgr_is_identifying(void);

esp_err_t prov_mgr_build_info_json(char *out, size_t out_size);
esp_err_t prov_mgr_handle_json(prov_carrier_t carrier, const char *req_json,
                               char *resp_buf, size_t resp_size);

#ifdef __cplusplus
}
#endif

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*prov_state_cb_t)(bool prov_open, bool provisioned);

esp_err_t prov_mgr_init(prov_state_cb_t state_cb);
void prov_mgr_open(uint32_t duration_s);
void prov_mgr_close(void);
bool prov_mgr_is_open(void);
uint32_t prov_mgr_remaining_s(void);

void prov_mgr_trigger_identify(void);
void prov_mgr_trigger_identify_s(uint32_t seconds);
bool prov_mgr_is_identifying(void);

esp_err_t prov_mgr_build_info_json(char *out, size_t out_size);
esp_err_t prov_mgr_handle_json(const char *req_json, char *resp_buf, size_t resp_size);

#ifdef __cplusplus
}
#endif

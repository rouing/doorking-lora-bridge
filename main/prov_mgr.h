#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "dks_bt_policy.h"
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

esp_err_t prov_mgr_build_info_json(char *out, size_t out_size, bool include_claim_code);
esp_err_t prov_mgr_handle_json(prov_carrier_t carrier, const char *req_json,
                               char *resp_buf, size_t resp_size);

#ifdef CONFIG_DKS_ENABLE_WIRELESS
void prov_mgr_bt_tick(uint64_t now_s);
void prov_mgr_on_ws_welcome(void);
void prov_mgr_on_ws_disconnect(void);
void prov_mgr_on_linked_changed(bool linked);
dks_bt_manual_result_t prov_mgr_ble_manual_start(void);
/** Remote-admin BLE toggle (bypasses the offline-recovery policy). Returns the resulting active state. */
bool prov_mgr_ble_set_enabled(bool enabled);
bool prov_mgr_is_ble_active(void);
#else
static inline void prov_mgr_bt_tick(uint64_t now_s) { (void)now_s; }
static inline void prov_mgr_on_ws_welcome(void) {}
static inline void prov_mgr_on_ws_disconnect(void) {}
static inline void prov_mgr_on_linked_changed(bool linked) { (void)linked; }
static inline dks_bt_manual_result_t prov_mgr_ble_manual_start(void)
{
    return DKS_BT_MANUAL_IGNORED_UNLINKED;
}
static inline bool prov_mgr_ble_set_enabled(bool enabled) { (void)enabled; return false; }
static inline bool prov_mgr_is_ble_active(void) { return false; }
#endif

#ifdef __cplusplus
}
#endif

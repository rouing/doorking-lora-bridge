#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DKS_CARRIER_BLE = 0,
    DKS_CARRIER_LAN,
    DKS_CARRIER_LAN_SEC2,
    DKS_CARRIER_BLE_SEC2,
    DKS_CARRIER_UART,
} dks_prov_carrier_t;

/**
 * Check whether a `configure` field name is allowed on the given provisioning
 * carrier and board wireless capability (PC-7).
 *
 * - `wifiSsid`, `wifiPass`, `wifiClear`: refused when `!wireless_enabled` (p4-eth)
 *   on EVERY carrier; refused on plain `DKS_CARRIER_LAN` even when `wireless_enabled`;
 *   allowed on `BLE`, `LAN_SEC2`, `BLE_SEC2`, `UART` when `wireless_enabled == true`.
 * - `serverHost`, `ethUseStatic`, `ethIp`, `ethNetmask`, `ethGateway`, `ethDns`,
 *   `hostname`: allowed on all carriers.
 * - `baudRate` and any unknown field: refused on all carriers.
 */
bool dks_carrier_field_allowed(dks_prov_carrier_t carrier,
                               bool wireless_enabled,
                               const char *field_name);

/**
 * True iff a provisioning carrier is transported over BLE.
 */
bool dks_prov_carrier_is_ble(dks_prov_carrier_t carrier);

/**
 * Return true iff an info response may include `claimCode`.
 * BLE carriers never include claimCode (linked or unlinked); LAN/UART carriers
 * include it only while unlinked.
 */
bool dks_prov_include_claim_code(bool carrier_is_ble, bool linked);

#ifdef __cplusplus
}
#endif

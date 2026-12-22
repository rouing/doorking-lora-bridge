#include "dks_carrier_fields.h"

#include <stddef.h>
#include <string.h>

static bool is_common_field(const char *field_name)
{
    return strcmp(field_name, "serverHost") == 0 ||
           strcmp(field_name, "ethUseStatic") == 0 ||
           strcmp(field_name, "ethIp") == 0 ||
           strcmp(field_name, "ethNetmask") == 0 ||
           strcmp(field_name, "ethGateway") == 0 ||
           strcmp(field_name, "ethDns") == 0 ||
           strcmp(field_name, "hostname") == 0;
}

static bool is_wireless_field(const char *field_name)
{
    return strcmp(field_name, "wifiSsid") == 0 ||
           strcmp(field_name, "wifiPass") == 0 ||
           strcmp(field_name, "wifiClear") == 0;
}

bool dks_carrier_field_allowed(dks_prov_carrier_t carrier,
                               bool wireless_enabled,
                               const char *field_name)
{
    if (!field_name || field_name[0] == '\0') {
        return false;
    }

    switch (carrier) {
    case DKS_CARRIER_BLE:
    case DKS_CARRIER_LAN_SEC2:
    case DKS_CARRIER_BLE_SEC2:
    case DKS_CARRIER_UART:
        if (is_common_field(field_name)) {
            return true;
        }
        if (wireless_enabled && is_wireless_field(field_name)) {
            return true;
        }
        return false;

    case DKS_CARRIER_LAN:
        return is_common_field(field_name);

    default:
        return false;
    }
}

bool dks_prov_carrier_is_ble(dks_prov_carrier_t carrier)
{
    return carrier == DKS_CARRIER_BLE || carrier == DKS_CARRIER_BLE_SEC2;
}

bool dks_prov_include_claim_code(bool carrier_is_ble, bool linked)
{
    return !carrier_is_ble && !linked;
}

#include "dks_carrier_fields.h"
#include "unity.h"

static void test_pc7_common_fields_all_carriers(void)
{
    const dks_prov_carrier_t carriers[] = {
        DKS_CARRIER_BLE,
        DKS_CARRIER_LAN,
        DKS_CARRIER_LAN_SEC2,
        DKS_CARRIER_BLE_SEC2,
        DKS_CARRIER_UART,
    };
    const char *common[] = {
        "serverHost",
        "ethUseStatic",
        "ethIp",
        "ethNetmask",
        "ethGateway",
        "ethDns",
        "hostname",
    };

    for (size_t c = 0; c < sizeof(carriers) / sizeof(carriers[0]); c++) {
        for (size_t f = 0; f < sizeof(common) / sizeof(common[0]); f++) {
            TEST_ASSERT_TRUE(dks_carrier_field_allowed(carriers[c], true, common[f]));
            TEST_ASSERT_TRUE(dks_carrier_field_allowed(carriers[c], false, common[f]));
        }
    }
}

static void test_pc7_wireless_fields(void)
{
    const char *wifi_fields[] = { "wifiSsid", "wifiPass", "wifiClear" };

    for (size_t f = 0; f < sizeof(wifi_fields) / sizeof(wifi_fields[0]); f++) {
        /* p4-eth (wireless_enabled = false): refused on EVERY carrier */
        TEST_ASSERT_FALSE(dks_carrier_field_allowed(DKS_CARRIER_BLE, false, wifi_fields[f]));
        TEST_ASSERT_FALSE(dks_carrier_field_allowed(DKS_CARRIER_LAN, false, wifi_fields[f]));
        TEST_ASSERT_FALSE(dks_carrier_field_allowed(DKS_CARRIER_LAN_SEC2, false, wifi_fields[f]));
        TEST_ASSERT_FALSE(dks_carrier_field_allowed(DKS_CARRIER_BLE_SEC2, false, wifi_fields[f]));
        TEST_ASSERT_FALSE(dks_carrier_field_allowed(DKS_CARRIER_UART, false, wifi_fields[f]));

        /* p4-wifi6 (wireless_enabled = true): refused on plain LAN, allowed on BLE/SEC2/UART */
        TEST_ASSERT_FALSE(dks_carrier_field_allowed(DKS_CARRIER_LAN, true, wifi_fields[f]));
        TEST_ASSERT_TRUE(dks_carrier_field_allowed(DKS_CARRIER_BLE, true, wifi_fields[f]));
        TEST_ASSERT_TRUE(dks_carrier_field_allowed(DKS_CARRIER_LAN_SEC2, true, wifi_fields[f]));
        TEST_ASSERT_TRUE(dks_carrier_field_allowed(DKS_CARRIER_BLE_SEC2, true, wifi_fields[f]));
        TEST_ASSERT_TRUE(dks_carrier_field_allowed(DKS_CARRIER_UART, true, wifi_fields[f]));
    }
}

static void test_pc7_removed_and_unknown_fields(void)
{
    const dks_prov_carrier_t carriers[] = {
        DKS_CARRIER_BLE,
        DKS_CARRIER_LAN,
        DKS_CARRIER_LAN_SEC2,
        DKS_CARRIER_BLE_SEC2,
        DKS_CARRIER_UART,
    };

    for (size_t c = 0; c < sizeof(carriers) / sizeof(carriers[0]); c++) {
        TEST_ASSERT_FALSE(dks_carrier_field_allowed(carriers[c], true, "baudRate"));
        TEST_ASSERT_FALSE(dks_carrier_field_allowed(carriers[c], false, "baudRate"));
        TEST_ASSERT_FALSE(dks_carrier_field_allowed(carriers[c], true, "usbVid"));
        TEST_ASSERT_FALSE(dks_carrier_field_allowed(carriers[c], true, "unknownField"));
        TEST_ASSERT_FALSE(dks_carrier_field_allowed(carriers[c], true, ""));
        TEST_ASSERT_FALSE(dks_carrier_field_allowed(carriers[c], true, NULL));
    }

    TEST_ASSERT_FALSE(dks_carrier_field_allowed((dks_prov_carrier_t)99, true, "serverHost"));
}

static void test_prov_carrier_ble_and_claim_code_policy(void)
{
    /* BLE carriers classified as BLE */
    TEST_ASSERT_TRUE(dks_prov_carrier_is_ble(DKS_CARRIER_BLE));
    TEST_ASSERT_TRUE(dks_prov_carrier_is_ble(DKS_CARRIER_BLE_SEC2));

    /* LAN and UART carriers classified as non-BLE */
    TEST_ASSERT_FALSE(dks_prov_carrier_is_ble(DKS_CARRIER_LAN));
    TEST_ASSERT_FALSE(dks_prov_carrier_is_ble(DKS_CARRIER_LAN_SEC2));
    TEST_ASSERT_FALSE(dks_prov_carrier_is_ble(DKS_CARRIER_UART));

    /* BLE NEVER includes claimCode (linked or unlinked) */
    TEST_ASSERT_FALSE(dks_prov_include_claim_code(dks_prov_carrier_is_ble(DKS_CARRIER_BLE), false));
    TEST_ASSERT_FALSE(dks_prov_include_claim_code(dks_prov_carrier_is_ble(DKS_CARRIER_BLE), true));
    TEST_ASSERT_FALSE(dks_prov_include_claim_code(dks_prov_carrier_is_ble(DKS_CARRIER_BLE_SEC2), false));
    TEST_ASSERT_FALSE(dks_prov_include_claim_code(dks_prov_carrier_is_ble(DKS_CARRIER_BLE_SEC2), true));

    /* LAN / serial include claimCode ONLY when unlinked */
    TEST_ASSERT_TRUE(dks_prov_include_claim_code(dks_prov_carrier_is_ble(DKS_CARRIER_LAN), false));
    TEST_ASSERT_FALSE(dks_prov_include_claim_code(dks_prov_carrier_is_ble(DKS_CARRIER_LAN), true));
    TEST_ASSERT_TRUE(dks_prov_include_claim_code(dks_prov_carrier_is_ble(DKS_CARRIER_LAN_SEC2), false));
    TEST_ASSERT_FALSE(dks_prov_include_claim_code(dks_prov_carrier_is_ble(DKS_CARRIER_LAN_SEC2), true));
    TEST_ASSERT_TRUE(dks_prov_include_claim_code(dks_prov_carrier_is_ble(DKS_CARRIER_UART), false));
    TEST_ASSERT_FALSE(dks_prov_include_claim_code(dks_prov_carrier_is_ble(DKS_CARRIER_UART), true));
}

void register_carrier_fields_tests(void)
{
    RUN_TEST(test_pc7_common_fields_all_carriers);
    RUN_TEST(test_pc7_wireless_fields);
    RUN_TEST(test_pc7_removed_and_unknown_fields);
    RUN_TEST(test_prov_carrier_ble_and_claim_code_policy);
}

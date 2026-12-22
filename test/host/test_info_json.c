#include <string.h>
#include "cJSON.h"
#include "dks_info_json.h"
#include "unity.h"

static bool array_has_str(const cJSON *arr, const char *target)
{
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, arr) {
        if (cJSON_IsString(item) && item->valuestring &&
            strcmp(item->valuestring, target) == 0) {
            return true;
        }
    }
    return false;
}

static void test_info_unlinked_wifi6_with_claim_code(void)
{
    const dks_info_params_t p = {
        .device_id = "0123456789abcdef",
        .firmware = "1.2.3",
        .board_variant = "p4-wifi6",
        .chip_rev = "3.0",
        .key_source = "ecdsa_efuse",
        .configured = true,
        .linked = false,
        .sec2_required = false,
        .identifying = true,
        .ble_reason = "unlinked",
        .claim_code = "ABCD-2345",
        .wireless_enabled = true,
        .ext_led_gpio = 4,
        .ext_btn_gpio = -1,
        .net_link = "wifi",
        .eth_use_static = false,
        .hostname = "dks-lora-bridge",
        .server_host = "bridge.example.com",
        .server_stage = "connected",
        .server_state = "pending",
        .serial_ready = true,
    };

    char buf[1024];
    TEST_ASSERT_TRUE(dks_info_format_json(&p, buf, sizeof(buf)));

    cJSON *root = cJSON_Parse(buf);
    TEST_ASSERT_NOT_NULL(root);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "ok")));
    TEST_ASSERT_EQUAL_STRING("0123456789abcdef",
                             cJSON_GetObjectItemCaseSensitive(root, "deviceId")->valuestring);
    TEST_ASSERT_EQUAL_STRING("p4-wifi6",
                             cJSON_GetObjectItemCaseSensitive(root, "boardVariant")->valuestring);
    TEST_ASSERT_EQUAL_STRING("3.0",
                             cJSON_GetObjectItemCaseSensitive(root, "chipRev")->valuestring);
    TEST_ASSERT_EQUAL_STRING("ecdsa_efuse",
                             cJSON_GetObjectItemCaseSensitive(root, "keySource")->valuestring);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "configured")));
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(root, "linked")));
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(root, "sec2Required")));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "identifying")));
    TEST_ASSERT_EQUAL_STRING("unlinked",
                             cJSON_GetObjectItemCaseSensitive(root, "bleReason")->valuestring);
    TEST_ASSERT_EQUAL_STRING("ABCD-2345",
                             cJSON_GetObjectItemCaseSensitive(root, "claimCode")->valuestring);

    const cJSON *features = cJSON_GetObjectItemCaseSensitive(root, "features");
    TEST_ASSERT_TRUE(cJSON_IsArray(features));
    TEST_ASSERT_TRUE(array_has_str(features, "local_setup_page"));
    TEST_ASSERT_TRUE(array_has_str(features, "serverHost"));
    TEST_ASSERT_TRUE(array_has_str(features, "wifi"));
    TEST_ASSERT_TRUE(array_has_str(features, "ble"));
    TEST_ASSERT_TRUE(array_has_str(features, "hw_ecdsa"));
    TEST_ASSERT_TRUE(array_has_str(features, "identify_led"));
    TEST_ASSERT_FALSE(array_has_str(features, "boot_button"));

    /* Removed legacy fields must not appear */
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(root, "publicKeySpkiB64"));
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(root, "provOpen"));
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(root, "provRemainingS"));

    cJSON_Delete(root);
}

static void test_info_linked_eth_omits_claim_code(void)
{
    const dks_info_params_t p = {
        .device_id = "fedcba9876543210",
        .firmware = "1.2.3",
        .board_variant = "p4-eth",
        .chip_rev = "3.1",
        .key_source = "nvs_sw",
        .configured = true,
        .linked = true,
        .sec2_required = true,
        .identifying = false,
        .ble_reason = NULL,
        .claim_code = "ABCD-2345", /* must be omitted when linked == true */
        .wireless_enabled = false,
        .ext_led_gpio = -1,
        .ext_btn_gpio = 12,
        .net_link = "ethernet",
        .eth_use_static = true,
        .hostname = "gate-north",
        .server_host = "bridge.example.com:443",
        .server_stage = "auth",
        .server_state = "assigned",
        .serial_ready = false,
    };

    char buf[1024];
    TEST_ASSERT_TRUE(dks_info_format_json(&p, buf, sizeof(buf)));

    cJSON *root = cJSON_Parse(buf);
    TEST_ASSERT_NOT_NULL(root);
    TEST_ASSERT_EQUAL_STRING("p4-eth",
                             cJSON_GetObjectItemCaseSensitive(root, "boardVariant")->valuestring);
    TEST_ASSERT_EQUAL_STRING("nvs_sw",
                             cJSON_GetObjectItemCaseSensitive(root, "keySource")->valuestring);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "linked")));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "sec2Required")));
    TEST_ASSERT_TRUE(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(root, "bleReason")));
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(root, "claimCode"));

    const cJSON *features = cJSON_GetObjectItemCaseSensitive(root, "features");
    TEST_ASSERT_TRUE(array_has_str(features, "local_setup_page"));
    TEST_ASSERT_TRUE(array_has_str(features, "serverHost"));
    TEST_ASSERT_FALSE(array_has_str(features, "wifi"));
    TEST_ASSERT_FALSE(array_has_str(features, "ble"));
    TEST_ASSERT_FALSE(array_has_str(features, "hw_ecdsa"));
    TEST_ASSERT_FALSE(array_has_str(features, "identify_led"));
    TEST_ASSERT_TRUE(array_has_str(features, "boot_button"));

    const cJSON *net = cJSON_GetObjectItemCaseSensitive(root, "network");
    TEST_ASSERT_EQUAL_STRING("ethernet", cJSON_GetObjectItemCaseSensitive(net, "link")->valuestring);
    TEST_ASSERT_EQUAL_STRING("static", cJSON_GetObjectItemCaseSensitive(net, "ipv4Mode")->valuestring);
    TEST_ASSERT_EQUAL_STRING("gate-north", cJSON_GetObjectItemCaseSensitive(net, "hostname")->valuestring);

    const cJSON *srv = cJSON_GetObjectItemCaseSensitive(root, "server");
    TEST_ASSERT_EQUAL_STRING("bridge.example.com:443", cJSON_GetObjectItemCaseSensitive(srv, "host")->valuestring);
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(srv, "url"));
    TEST_ASSERT_EQUAL_STRING("auth", cJSON_GetObjectItemCaseSensitive(srv, "stage")->valuestring);
    TEST_ASSERT_EQUAL_STRING("assigned", cJSON_GetObjectItemCaseSensitive(srv, "state")->valuestring);

    cJSON_Delete(root);
}

void register_info_json_tests(void)
{
    RUN_TEST(test_info_unlinked_wifi6_with_claim_code);
    RUN_TEST(test_info_linked_eth_omits_claim_code);
}

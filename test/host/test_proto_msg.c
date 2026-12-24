#include "dks_proto_msg.h"
#include "unity.h"

#include <string.h>

static bool json_has_feature(const cJSON *features, const char *name)
{
    if (!cJSON_IsArray(features)) {
        return false;
    }
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, features)
    {
        if (cJSON_IsString(item) && item->valuestring && strcmp(item->valuestring, name) == 0) {
            return true;
        }
    }
    return false;
}

static void test_proto_u32_session_id_and_written_wrap(void)
{
    cJSON *n_zero = cJSON_CreateNumber(0.0);
    cJSON *n_max = cJSON_CreateNumber(4294967295.0);
    cJSON *n_over = cJSON_CreateNumber(4294967296.0);
    cJSON *n_neg = cJSON_CreateNumber(-1.0);
    cJSON *n_frac = cJSON_CreateNumber(12.5);
    cJSON *s_str = cJSON_CreateString("123");
    cJSON *b_bool = cJSON_CreateBool(true);

    uint32_t out = 99U;
    TEST_ASSERT_FALSE(dks_proto_parse_session_id(n_zero, &out));
    TEST_ASSERT_TRUE(dks_proto_parse_u32(n_zero, &out));
    TEST_ASSERT_EQUAL_UINT32(0U, out);

    TEST_ASSERT_TRUE(dks_proto_parse_session_id(n_max, &out));
    TEST_ASSERT_EQUAL_UINT32(4294967295U, out);

    TEST_ASSERT_FALSE(dks_proto_parse_session_id(n_over, &out));
    TEST_ASSERT_FALSE(dks_proto_parse_session_id(n_neg, &out));
    TEST_ASSERT_FALSE(dks_proto_parse_session_id(n_frac, &out));
    TEST_ASSERT_FALSE(dks_proto_parse_session_id(s_str, &out));
    TEST_ASSERT_FALSE(dks_proto_parse_session_id(b_bool, &out));
    TEST_ASSERT_FALSE(dks_proto_parse_session_id(NULL, &out));

    cJSON_Delete(n_zero);
    cJSON_Delete(n_max);
    cJSON_Delete(n_over);
    cJSON_Delete(n_neg);
    cJSON_Delete(n_frac);
    cJSON_Delete(s_str);
    cJSON_Delete(b_bool);

    /* Round-trip max uint32 session ack and wrapped uint32 credit */
    cJSON *ack = dks_proto_build_session_ack(4294967295U, "open");
    TEST_ASSERT_NOT_NULL(ack);
    char *ack_str = cJSON_PrintUnformatted(ack);
    TEST_ASSERT_NOT_NULL(ack_str);
    cJSON_Delete(ack);

    cJSON *ack_parsed = cJSON_Parse(ack_str);
    cJSON_free(ack_str);
    TEST_ASSERT_NOT_NULL(ack_parsed);
    uint32_t parsed_id = 0;
    TEST_ASSERT_TRUE(dks_proto_parse_session_id(cJSON_GetObjectItemCaseSensitive(ack_parsed, "id"), &parsed_id));
    TEST_ASSERT_EQUAL_UINT32(4294967295U, parsed_id);
    cJSON_Delete(ack_parsed);

    uint32_t written = 4294967290U;
    written += 10U; /* wraps mod 2^32 to 4 */
    TEST_ASSERT_EQUAL_UINT32(4U, written);

    cJSON *cred = dks_proto_build_credit(4294967295U, written);
    TEST_ASSERT_NOT_NULL(cred);
    char *cred_str = cJSON_PrintUnformatted(cred);
    TEST_ASSERT_NOT_NULL(cred_str);
    cJSON_Delete(cred);

    cJSON *cred_parsed = cJSON_Parse(cred_str);
    cJSON_free(cred_str);
    TEST_ASSERT_NOT_NULL(cred_parsed);
    uint32_t parsed_written = 0;
    TEST_ASSERT_TRUE(dks_proto_parse_u32(cJSON_GetObjectItemCaseSensitive(cred_parsed, "written"), &parsed_written));
    TEST_ASSERT_EQUAL_UINT32(4U, parsed_written);
    cJSON_Delete(cred_parsed);
}

static void test_proto_auth_header_crlf(void)
{
    char buf[128];
    TEST_ASSERT_TRUE(dks_proto_build_auth_header("0123456789abcdef", buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("Authorization: DKS-Bridge 0123456789abcdef\r\n", buf);

    char tiny[16];
    TEST_ASSERT_FALSE(dks_proto_build_auth_header("0123456789abcdef", tiny, sizeof(tiny)));
    TEST_ASSERT_FALSE(dks_proto_build_auth_header("", buf, sizeof(buf)));
    TEST_ASSERT_FALSE(dks_proto_build_auth_header(NULL, buf, sizeof(buf)));
}

static void test_proto_hello_metadata_and_gpio_matrix(void)
{
    const char *hash64 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    /* p4-eth, unlinked, nvs_sw, no ext GPIOs */
    dks_hello_params_t p = {
        .firmware = "1.2.0",
        .board = "waveshare-esp32-p4-poe-eth",
        .board_variant = "p4-eth",
        .chip_rev = "3.1",
        .key_source = "nvs_sw",
        .link = "ethernet",
        .serial_ready = true,
        .linked = false,
        .local_user_gen = 0,
        .claim_code_hash = hash64,
        .wireless_enabled = false,
        .local_auth_enabled = false,
        .ext_led_gpio = -1,
        .ext_btn_gpio = -1,
    };

    cJSON *h1 = dks_proto_build_hello(&p);
    TEST_ASSERT_NOT_NULL(h1);
    TEST_ASSERT_EQUAL_STRING("p4-eth", cJSON_GetObjectItemCaseSensitive(h1, "boardVariant")->valuestring);
    TEST_ASSERT_EQUAL_STRING("3.1", cJSON_GetObjectItemCaseSensitive(h1, "chipRev")->valuestring);
    TEST_ASSERT_EQUAL_STRING("nvs_sw", cJSON_GetObjectItemCaseSensitive(h1, "keySource")->valuestring);
    TEST_ASSERT_EQUAL_INT(19200, cJSON_GetObjectItemCaseSensitive(h1, "serialBaud")->valueint);
    TEST_ASSERT_EQUAL_STRING(hash64, cJSON_GetObjectItemCaseSensitive(h1, "claimCodeHash")->valuestring);
    const cJSON *f1 = cJSON_GetObjectItemCaseSensitive(h1, "features");
    TEST_ASSERT_TRUE(json_has_feature(f1, "serverHost"));
    TEST_ASSERT_FALSE(json_has_feature(f1, "wifi"));
    TEST_ASSERT_FALSE(json_has_feature(f1, "ble"));
    TEST_ASSERT_FALSE(json_has_feature(f1, "local_auth"));
    TEST_ASSERT_FALSE(json_has_feature(f1, "hw_ecdsa"));
    TEST_ASSERT_FALSE(json_has_feature(f1, "identify_led"));
    TEST_ASSERT_FALSE(json_has_feature(f1, "boot_button"));
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(h1, "linked")));
    TEST_ASSERT_EQUAL_INT(0, cJSON_GetObjectItemCaseSensitive(h1, "localUserGen")->valueint);
    cJSON_Delete(h1);

    /* p4-wifi6, linked=true (claimCodeHash omitted!), local_auth=true, console_auth=true, ecdsa_efuse, LED=4, BTN=-1 */
    p.board = "waveshare-esp32-p4-nano-wifi6-db";
    p.board_variant = "p4-wifi6";
    p.key_source = "ecdsa_efuse";
    p.linked = true;
    p.local_user_gen = 3U;
    p.wireless_enabled = true;
    p.local_auth_enabled = true;
    p.console_auth_enabled = true;
    p.ext_led_gpio = 4;
    p.ext_btn_gpio = -1;
    cJSON *h2 = dks_proto_build_hello(&p);
    TEST_ASSERT_NOT_NULL(h2);
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(h2, "claimCodeHash"));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(h2, "linked")));
    TEST_ASSERT_EQUAL_INT(3, cJSON_GetObjectItemCaseSensitive(h2, "localUserGen")->valueint);
    const cJSON *f2 = cJSON_GetObjectItemCaseSensitive(h2, "features");
    TEST_ASSERT_TRUE(json_has_feature(f2, "wifi"));
    TEST_ASSERT_TRUE(json_has_feature(f2, "ble"));
    TEST_ASSERT_TRUE(json_has_feature(f2, "local_auth"));
    TEST_ASSERT_TRUE(json_has_feature(f2, "console_auth"));
    TEST_ASSERT_TRUE(json_has_feature(f2, "hw_ecdsa"));
    TEST_ASSERT_TRUE(json_has_feature(f2, "identify_led"));
    TEST_ASSERT_FALSE(json_has_feature(f2, "boot_button"));
    cJSON_Delete(h2);

    /* LED=-1, BTN=5 */
    p.ext_led_gpio = -1;
    p.ext_btn_gpio = 5;
    cJSON *h3 = dks_proto_build_hello(&p);
    const cJSON *f3 = cJSON_GetObjectItemCaseSensitive(h3, "features");
    TEST_ASSERT_FALSE(json_has_feature(f3, "identify_led"));
    TEST_ASSERT_TRUE(json_has_feature(f3, "boot_button"));
    cJSON_Delete(h3);

    /* LED=4, BTN=5 */
    p.ext_led_gpio = 4;
    p.ext_btn_gpio = 5;
    cJSON *h4 = dks_proto_build_hello(&p);
    const cJSON *f4 = cJSON_GetObjectItemCaseSensitive(h4, "features");
    TEST_ASSERT_TRUE(json_has_feature(f4, "identify_led"));
    TEST_ASSERT_TRUE(json_has_feature(f4, "boot_button"));
    cJSON_Delete(h4);
}

static void test_proto_status_fixed_baud_and_rssi(void)
{
    dks_status_params_t st = {
        .serial_ready = true,
        .is_wifi = false,
        .wifi_rssi = -55,
        .uptime_s = 42,
        .rx_bytes = 100,
        .tx_bytes = 200,
        .dropped = 0,
        .radio = "ok",
        .linked = false,
        .local_user_gen = 0,
    };

    cJSON *s1 = dks_proto_build_status(&st);
    TEST_ASSERT_NOT_NULL(s1);
    TEST_ASSERT_EQUAL_INT(19200, cJSON_GetObjectItemCaseSensitive(s1, "serialBaud")->valueint);
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(s1, "wifiRssi"));
    cJSON_Delete(s1);

    st.is_wifi = true;
    cJSON *s2 = dks_proto_build_status(&st);
    TEST_ASSERT_NOT_NULL(s2);
    TEST_ASSERT_EQUAL_INT(-55, cJSON_GetObjectItemCaseSensitive(s2, "wifiRssi")->valueint);
    cJSON_Delete(s2);
}

static void test_json_depth_limit(void)
{
    /* 200-deep nested array must be rejected by both pre-check and cJSON_Parse */
    char deep[402];
    memset(deep, '[', 200);
    memset(deep + 200, ']', 200);
    deep[400] = '\0';

    TEST_ASSERT_FALSE(dks_json_check_depth(deep, 16U));
    cJSON *parsed = cJSON_Parse(deep);
    TEST_ASSERT_NULL(parsed);

    /* Exact boundary: 16 allowed, 17 rejected */
    char d16[33];
    memset(d16, '[', 16);
    memset(d16 + 16, ']', 16);
    d16[32] = '\0';
    TEST_ASSERT_TRUE(dks_json_check_depth(d16, 16U));

    char d17[35];
    memset(d17, '[', 17);
    memset(d17 + 17, ']', 17);
    d17[34] = '\0';
    TEST_ASSERT_FALSE(dks_json_check_depth(d17, 16U));

    /* Brackets and escaped quotes inside string literals must not count toward depth */
    TEST_ASSERT_TRUE(dks_json_check_depth("{\"op\":\"configure\",\"val\":\"[[[[[[[[[[[[[[[[[[[[\\\"[[[[\"}", 16U));
}

static void test_proto_ota_features_and_messages(void)
{
    dks_hello_params_t hp = {
        .firmware = "1.0.0",
        .board = "waveshare-esp32-p4-poe-eth",
        .board_variant = "p4-eth",
        .chip_rev = "3.0",
        .key_source = "nvs_sw",
        .link = "ethernet",
        .serial_ready = true,
        .linked = true,
        .local_user_gen = 1U,
        .ota_enabled = true,
        .ext_led_gpio = -1,
        .ext_btn_gpio = -1,
    };
    cJSON *hello = dks_proto_build_hello(&hp);
    TEST_ASSERT_NOT_NULL(hello);
    cJSON *features = cJSON_GetObjectItemCaseSensitive(hello, "features");
    TEST_ASSERT_NOT_NULL(features);
    bool found_ota = false;
    cJSON *el = NULL;
    cJSON_ArrayForEach(el, features)
    {
        if (cJSON_IsString(el) && el->valuestring && strcmp(el->valuestring, "ota") == 0) {
            found_ota = true;
        }
    }
    TEST_ASSERT_TRUE(found_ota);
    cJSON_Delete(hello);

    cJSON *prog = dks_proto_build_ota_progress("rel-1", 512000U, 1024000U, 50U);
    TEST_ASSERT_NOT_NULL(prog);
    TEST_ASSERT_EQUAL_STRING("ota_progress", cJSON_GetObjectItemCaseSensitive(prog, "type")->valuestring);
    TEST_ASSERT_EQUAL_STRING("rel-1", cJSON_GetObjectItemCaseSensitive(prog, "releaseId")->valuestring);
    TEST_ASSERT_EQUAL_UINT32(512000U, (uint32_t)cJSON_GetObjectItemCaseSensitive(prog, "bytesWritten")->valuedouble);
    TEST_ASSERT_EQUAL_UINT32(1024000U, (uint32_t)cJSON_GetObjectItemCaseSensitive(prog, "totalBytes")->valuedouble);
    TEST_ASSERT_EQUAL_UINT32(50U, (uint32_t)cJSON_GetObjectItemCaseSensitive(prog, "percent")->valuedouble);
    cJSON_Delete(prog);

    cJSON *res_ok = dks_proto_build_ota_result("rel-1", true, NULL, true);
    TEST_ASSERT_NOT_NULL(res_ok);
    TEST_ASSERT_EQUAL_STRING("ota_result", cJSON_GetObjectItemCaseSensitive(res_ok, "type")->valuestring);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(res_ok, "ok")));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(res_ok, "restarting")));
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(res_ok, "error"));
    cJSON_Delete(res_ok);

    cJSON *res_err = dks_proto_build_ota_result("rel-1", false, "ota_sha256_mismatch", false);
    TEST_ASSERT_NOT_NULL(res_err);
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(res_err, "ok")));
    TEST_ASSERT_EQUAL_STRING("ota_sha256_mismatch", cJSON_GetObjectItemCaseSensitive(res_err, "error")->valuestring);
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(res_err, "restarting"));
    cJSON_Delete(res_err);
}

static void test_display_sanitize_strips_control_bytes(void)
{
    char out[32];
    /* C0 (0x01, \n), DEL (0x7F), 8-bit C1 (0x80, 0x9F) stripped; 0xA0 and 0xC3 0xA9 (UTF-8 e-acute) kept. */
    const char *in = "A\x01"
                     "B\n"
                     "C\x7F"
                     "D\x80"
                     "E\x9F"
                     "F\xA0"
                     "\xC3\xA9";
    size_t n = dks_display_sanitize(in, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("ABCDEF\xA0\xC3\xA9", out);
    TEST_ASSERT_EQUAL_UINT32(strlen(out), (uint32_t)n);

    /* Truncates to dst_cap - 1 and always NUL terminates. */
    char small[4];
    TEST_ASSERT_EQUAL_UINT32(3U, (uint32_t)dks_display_sanitize("abcdef", small, sizeof(small)));
    TEST_ASSERT_EQUAL_STRING("abc", small);

    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)dks_display_sanitize(NULL, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)dks_display_sanitize("x", out, 0U));
}

void register_proto_msg_tests(void)
{
    RUN_TEST(test_proto_u32_session_id_and_written_wrap);
    RUN_TEST(test_proto_auth_header_crlf);
    RUN_TEST(test_proto_hello_metadata_and_gpio_matrix);
    RUN_TEST(test_proto_status_fixed_baud_and_rssi);
    RUN_TEST(test_json_depth_limit);
    RUN_TEST(test_display_sanitize_strips_control_bytes);
    RUN_TEST(test_proto_ota_features_and_messages);
}

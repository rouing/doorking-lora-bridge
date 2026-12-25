#include "dks_ota_policy.h"

#include <stdint.h>
#include <string.h>
#include "cJSON.h"
#include "unity.h"

static void build_test_image(uint8_t *buf, size_t len, uint32_t magic, const char *project_name, bool nul_term)
{
    memset(buf, 0, len);
    buf[DKS_OTA_APP_DESC_OFFSET + 0U] = (uint8_t)(magic & 0xFFU);
    buf[DKS_OTA_APP_DESC_OFFSET + 1U] = (uint8_t)((magic >> 8U) & 0xFFU);
    buf[DKS_OTA_APP_DESC_OFFSET + 2U] = (uint8_t)((magic >> 16U) & 0xFFU);
    buf[DKS_OTA_APP_DESC_OFFSET + 3U] = (uint8_t)((magic >> 24U) & 0xFFU);
    if (project_name) {
        if (nul_term) {
            size_t n = strlen(project_name);
            if (n >= DKS_OTA_PROJECT_NAME_LEN) {
                n = DKS_OTA_PROJECT_NAME_LEN - 1U;
            }
            memcpy(buf + DKS_OTA_PROJECT_NAME_OFFSET, project_name, n);
            buf[DKS_OTA_PROJECT_NAME_OFFSET + n] = '\0';
        } else {
            memset(buf + DKS_OTA_PROJECT_NAME_OFFSET, 'A', DKS_OTA_PROJECT_NAME_LEN);
        }
    }
}

static void test_ota_variant_validation(void)
{
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_validate_variant("p4-eth", "p4-eth"));
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_validate_variant("p4-wifi6", "p4-wifi6"));
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_validate_variant("p4-nano", "p4-nano"));

    TEST_ASSERT_EQUAL(DKS_OTA_ERR_VARIANT_MISMATCH, dks_ota_validate_variant("p4-wifi6", "p4-eth"));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_VARIANT_MISMATCH, dks_ota_validate_variant("p4-eth", "p4-wifi6"));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_VARIANT_MISMATCH, dks_ota_validate_variant("p4-nano", "p4-wifi6"));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_VARIANT_MISMATCH, dks_ota_validate_variant("p4-wifi6", "p4-nano"));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_VARIANT_MISMATCH, dks_ota_validate_variant("p4-nano", "p4-eth"));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_VARIANT_MISMATCH, dks_ota_validate_variant("p4-eth", "p4-nano"));
    TEST_ASSERT_EQUAL_STRING("ota_variant_mismatch", dks_ota_err_code(DKS_OTA_ERR_VARIANT_MISMATCH));

    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_FIELD, dks_ota_validate_variant(NULL, "p4-eth"));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_FIELD, dks_ota_validate_variant("", "p4-eth"));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_FIELD, dks_ota_validate_variant("s3", "p4-eth"));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_FIELD, dks_ota_validate_variant("p4-eth-poe", "p4-eth"));
    TEST_ASSERT_EQUAL_STRING("invalid_field", dks_ota_err_code(DKS_OTA_ERR_INVALID_FIELD));
}

static void test_ota_check_app_desc_cases(void)
{
    uint8_t buf[DKS_OTA_APP_DESC_MIN_LEN];

    /* 287 bytes is not enough */
    build_test_image(buf, sizeof(buf), DKS_OTA_APP_DESC_MAGIC, "dks-bridge-p4-eth", true);
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_NEED_MORE,
                      dks_ota_check_app_desc(buf, DKS_OTA_APP_DESC_MIN_LEN - 1U, "dks-bridge-p4-eth"));

    /* 288 bytes with wrong magic -> ota_verify_failed */
    build_test_image(buf, sizeof(buf), 0x12345678UL, "dks-bridge-p4-eth", true);
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_VERIFY_FAILED, dks_ota_check_app_desc(buf, sizeof(buf), "dks-bridge-p4-eth"));
    TEST_ASSERT_EQUAL_STRING("ota_verify_failed", dks_ota_err_code(DKS_OTA_ERR_VERIFY_FAILED));

    /* Right magic, other variant's project_name -> ota_variant_mismatch */
    build_test_image(buf, sizeof(buf), DKS_OTA_APP_DESC_MAGIC, "dks-bridge-p4-wifi6", true);
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_VARIANT_MISMATCH, dks_ota_check_app_desc(buf, sizeof(buf), "dks-bridge-p4-eth"));

    /* Right magic, non-NUL-terminated project_name -> ota_variant_mismatch */
    build_test_image(buf, sizeof(buf), DKS_OTA_APP_DESC_MAGIC, "dks-bridge-p4-eth", false);
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_VARIANT_MISMATCH, dks_ota_check_app_desc(buf, sizeof(buf), "dks-bridge-p4-eth"));

    /* Right magic, matching project_name -> OK */
    build_test_image(buf, sizeof(buf), DKS_OTA_APP_DESC_MAGIC, "dks-bridge-p4-eth", true);
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_check_app_desc(buf, sizeof(buf), "dks-bridge-p4-eth"));

    /* p4-nano project_name accepted for p4-nano, rejected for p4-wifi6 / p4-eth */
    build_test_image(buf, sizeof(buf), DKS_OTA_APP_DESC_MAGIC, "dks-bridge-p4-nano", true);
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_check_app_desc(buf, sizeof(buf), "dks-bridge-p4-nano"));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_VARIANT_MISMATCH, dks_ota_check_app_desc(buf, sizeof(buf), "dks-bridge-p4-wifi6"));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_VARIANT_MISMATCH, dks_ota_check_app_desc(buf, sizeof(buf), "dks-bridge-p4-eth"));
}

static void test_ota_release_id_and_url_build(void)
{
    TEST_ASSERT_TRUE(dks_ota_is_valid_release_id("a"));
    TEST_ASSERT_TRUE(dks_ota_is_valid_release_id("rel_2026-12-14_v1"));
    char max_id[65];
    memset(max_id, 'x', 64);
    max_id[64] = '\0';
    TEST_ASSERT_TRUE(dks_ota_is_valid_release_id(max_id));

    char too_long[66];
    memset(too_long, 'x', 65);
    too_long[65] = '\0';
    TEST_ASSERT_FALSE(dks_ota_is_valid_release_id(too_long));
    TEST_ASSERT_FALSE(dks_ota_is_valid_release_id(NULL));
    TEST_ASSERT_FALSE(dks_ota_is_valid_release_id(""));
    TEST_ASSERT_FALSE(dks_ota_is_valid_release_id("../secret"));
    TEST_ASSERT_FALSE(dks_ota_is_valid_release_id("rel/1"));
    TEST_ASSERT_FALSE(dks_ota_is_valid_release_id("rel.1"));
    TEST_ASSERT_FALSE(dks_ota_is_valid_release_id("rel 1"));

    char url[DKS_OTA_URL_MAX];
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_build_url("gate.example.com", "rel-1", url, sizeof(url)));
    TEST_ASSERT_EQUAL_STRING("https://gate.example.com/api/bridge/v1/ota/rel-1", url);

    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_build_url("GATE.EXAMPLE.COM.:443", "rel_2", url, sizeof(url)));
    TEST_ASSERT_EQUAL_STRING("https://gate.example.com:443/api/bridge/v1/ota/rel_2", url);

    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_RELEASE, dks_ota_build_url("gate.example.com", "../bad", url, sizeof(url)));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_FIELD,
                      dks_ota_build_url("wss://gate.example.com/api/bridge/v1", "rel-1", url, sizeof(url)));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_FIELD, dks_ota_build_url("gate.example.com:444", "rel-1", url, sizeof(url)));
}

static void test_ota_http_status_sha_size_and_guards(void)
{
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_map_http_status(200));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_REDIRECT_REFUSED, dks_ota_map_http_status(300));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_REDIRECT_REFUSED, dks_ota_map_http_status(301));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_REDIRECT_REFUSED, dks_ota_map_http_status(302));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_REDIRECT_REFUSED, dks_ota_map_http_status(307));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_REDIRECT_REFUSED, dks_ota_map_http_status(308));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_REDIRECT_REFUSED, dks_ota_map_http_status(399));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_DOWNLOAD_FAILED, dks_ota_map_http_status(401));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_DOWNLOAD_FAILED, dks_ota_map_http_status(404));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_DOWNLOAD_FAILED, dks_ota_map_http_status(500));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_DOWNLOAD_FAILED, dks_ota_map_http_status(0));

    TEST_ASSERT_TRUE(dks_ota_is_valid_sha256_hex("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
    TEST_ASSERT_FALSE(dks_ota_is_valid_sha256_hex("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcde"));
    TEST_ASSERT_FALSE(dks_ota_is_valid_sha256_hex("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeg"));

    TEST_ASSERT_FALSE(dks_ota_is_valid_size(0U, DKS_OTA_MAX_PARTITION_SIZE));
    TEST_ASSERT_FALSE(dks_ota_is_valid_size(1U, DKS_OTA_MAX_PARTITION_SIZE));
    TEST_ASSERT_FALSE(dks_ota_is_valid_size(DKS_OTA_APP_DESC_MIN_LEN - 1U, DKS_OTA_MAX_PARTITION_SIZE));
    TEST_ASSERT_TRUE(dks_ota_is_valid_size(DKS_OTA_APP_DESC_MIN_LEN, DKS_OTA_MAX_PARTITION_SIZE));
    TEST_ASSERT_TRUE(dks_ota_is_valid_size(DKS_OTA_MAX_PARTITION_SIZE, DKS_OTA_MAX_PARTITION_SIZE));
    TEST_ASSERT_FALSE(dks_ota_is_valid_size(DKS_OTA_MAX_PARTITION_SIZE + 1U, DKS_OTA_MAX_PARTITION_SIZE));

    dks_ota_guard_state_t st = {0};
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_check_start_guards(&st));

    st.ota_in_progress = true;
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_IN_PROGRESS, dks_ota_check_start_guards(&st));
    st.ota_in_progress = false;

    st.rollback_pending = true;
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_ROLLBACK_PENDING, dks_ota_check_start_guards(&st));
    st.rollback_pending = false;

    st.session_active = true;
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_SESSION_OPEN, dks_ota_check_start_guards(&st));
    st.session_active = false;

    st.rct_active = true;
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_BUSY, dks_ota_check_start_guards(&st));
    st.rct_active = false;

    st.stick_update_active = true;
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_BUSY, dks_ota_check_start_guards(&st));
}

static void test_ota_progress_throttle_and_abort(void)
{
    dks_ota_progress_throttle_t t;
    dks_ota_progress_init(&t);
    uint8_t pct = 0U;

    /* First frame always sent */
    TEST_ASSERT_TRUE(dks_ota_progress_should_send(&t, 0U, 1000U, 100ULL, &pct));
    TEST_ASSERT_EQUAL_UINT8(0U, pct);

    /* +5% at +500ms -> suppressed */
    TEST_ASSERT_FALSE(dks_ota_progress_should_send(&t, 50U, 1000U, 600ULL, &pct));
    TEST_ASSERT_EQUAL_UINT8(5U, pct);

    /* +10% at +700ms -> sent */
    TEST_ASSERT_TRUE(dks_ota_progress_should_send(&t, 100U, 1000U, 800ULL, &pct));
    TEST_ASSERT_EQUAL_UINT8(10U, pct);

    /* +2% at +2000ms -> sent due to 2000ms timer */
    TEST_ASSERT_TRUE(dks_ota_progress_should_send(&t, 120U, 1000U, 2800ULL, &pct));
    TEST_ASSERT_EQUAL_UINT8(12U, pct);

    /* 100% -> always sent */
    TEST_ASSERT_TRUE(dks_ota_progress_should_send(&t, 1000U, 1000U, 2900ULL, &pct));
    TEST_ASSERT_EQUAL_UINT8(100U, pct);

    /* Duplicate 100% -> suppressed */
    TEST_ASSERT_FALSE(dks_ota_progress_should_send(&t, 1000U, 1000U, 5000ULL, &pct));

    /* Abort checks */
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_NOT_ACTIVE, dks_ota_check_abort(false, NULL, NULL));
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_check_abort(true, "rel-1", NULL));
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_check_abort(true, "rel-1", ""));
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_check_abort(true, "rel-1", "rel-1"));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_NOT_ACTIVE, dks_ota_check_abort(true, "rel-1", "rel-2"));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_RELEASE, dks_ota_check_abort(true, "rel-1", "bad/id"));
}

static void test_ota_pq_sig_validation(void)
{
    TEST_ASSERT_TRUE(dks_ota_validate_pq_sig(NULL, NULL, 0U, NULL, 0U, NULL, 0U));

    cJSON *valid = cJSON_Parse("{\"alg\":\"ml-dsa-65\",\"keyId\":\"k1\",\"sigB64\":\"AAAA\"}");
    TEST_ASSERT_NOT_NULL(valid);
    char alg[DKS_OTA_PQ_ALG_MAX];
    char kid[DKS_OTA_PQ_KEY_ID_MAX];
    char sig[DKS_OTA_PQ_SIG_B64_MAX];
    TEST_ASSERT_TRUE(dks_ota_validate_pq_sig(valid, alg, sizeof(alg), kid, sizeof(kid), sig, sizeof(sig)));
    TEST_ASSERT_EQUAL_STRING("ml-dsa-65", alg);
    TEST_ASSERT_EQUAL_STRING("k1", kid);
    TEST_ASSERT_EQUAL_STRING("AAAA", sig);
    cJSON_Delete(valid);

    cJSON *bad_b64 = cJSON_Parse("{\"alg\":\"ml-dsa-65\",\"keyId\":\"k1\",\"sigB64\":\"not!b64\"}");
    TEST_ASSERT_FALSE(dks_ota_validate_pq_sig(bad_b64, NULL, 0U, NULL, 0U, NULL, 0U));
    cJSON_Delete(bad_b64);

    cJSON *missing_kid = cJSON_Parse("{\"alg\":\"ml-dsa-65\",\"sigB64\":\"AAAA\"}");
    TEST_ASSERT_FALSE(dks_ota_validate_pq_sig(missing_kid, NULL, 0U, NULL, 0U, NULL, 0U));
    cJSON_Delete(missing_kid);

    cJSON *not_obj = cJSON_Parse("\"string\"");
    TEST_ASSERT_FALSE(dks_ota_validate_pq_sig(not_obj, NULL, 0U, NULL, 0U, NULL, 0U));
    cJSON_Delete(not_obj);
}

static void test_ota_local_transport_and_ble_auth(void)
{
    dks_ota_local_transport_t transport = DKS_OTA_LOCAL_TRANSPORT_LAN;
    TEST_ASSERT_TRUE(dks_ota_local_transport_for_carrier(DKS_CARRIER_BLE, &transport));
    TEST_ASSERT_EQUAL(DKS_OTA_LOCAL_TRANSPORT_BLE, transport);
    TEST_ASSERT_TRUE(dks_ota_local_transport_for_carrier(DKS_CARRIER_BLE_SEC2, &transport));
    TEST_ASSERT_EQUAL(DKS_OTA_LOCAL_TRANSPORT_BLE, transport);
    TEST_ASSERT_TRUE(dks_ota_local_transport_for_carrier(DKS_CARRIER_LAN, &transport));
    TEST_ASSERT_EQUAL(DKS_OTA_LOCAL_TRANSPORT_LAN, transport);
    TEST_ASSERT_TRUE(dks_ota_local_transport_for_carrier(DKS_CARRIER_LAN_SEC2, &transport));
    TEST_ASSERT_EQUAL(DKS_OTA_LOCAL_TRANSPORT_LAN, transport);
    TEST_ASSERT_FALSE(dks_ota_local_transport_for_carrier(DKS_CARRIER_UART, &transport));
    /* NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange) -- intentional out-of-range enum test */
    TEST_ASSERT_FALSE(dks_ota_local_transport_for_carrier((dks_prov_carrier_t)99, &transport));
    TEST_ASSERT_FALSE(dks_ota_local_transport_for_carrier(DKS_CARRIER_LAN, NULL));

    /* Unlinked BLE OTA write allowed regardless of Sec2 state */
    TEST_ASSERT_TRUE(dks_ota_ble_write_allowed(false, false));
    TEST_ASSERT_TRUE(dks_ota_ble_write_allowed(false, true));

    /* Linked BLE OTA write rejected unless Sec2 is authenticated */
    TEST_ASSERT_FALSE(dks_ota_ble_write_allowed(true, false));
    TEST_ASSERT_TRUE(dks_ota_ble_write_allowed(true, true));
}

static void test_ota_local_begin_guards(void)
{
    const size_t part = (size_t)DKS_OTA_MAX_PARTITION_SIZE;

    /* Valid begin */
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_can_start_local(false, false, false, DKS_OTA_APP_DESC_MIN_LEN, part));
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_can_start_local(false, false, false, part, part));

    /* Mutual exclusion: cloud active blocks local, local active blocks second local */
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_IN_PROGRESS, dks_ota_can_start_local(true, false, false, 1024U, part));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_IN_PROGRESS, dks_ota_can_start_local(false, true, false, 1024U, part));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_IN_PROGRESS, dks_ota_can_start_local(true, true, false, 1024U, part));

    /* Rollback pending blocks local begin */
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_ROLLBACK_PENDING, dks_ota_can_start_local(false, false, true, 1024U, part));

    /* Size bounds: < 288, > part_size, or missing partition (0) */
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_SIZE, dks_ota_can_start_local(false, false, false, 0U, part));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_SIZE,
                      dks_ota_can_start_local(false, false, false, DKS_OTA_APP_DESC_MIN_LEN - 1U, part));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_SIZE, dks_ota_can_start_local(false, false, false, part + 1U, part));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_SIZE, dks_ota_can_start_local(false, false, false, 1024U, 0U));
    TEST_ASSERT_EQUAL_STRING("invalid_size", dks_ota_err_code(DKS_OTA_ERR_INVALID_SIZE));
}

static void test_ota_local_write_and_finish_guards(void)
{
    /* Inactive session */
    TEST_ASSERT_EQUAL(
        DKS_OTA_ERR_NOT_ACTIVE,
        dks_ota_check_local_write(false, DKS_OTA_LOCAL_TRANSPORT_BLE, DKS_OTA_LOCAL_TRANSPORT_BLE, 0U, 0U, 16U, 1024U));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_NOT_ACTIVE,
                      dks_ota_check_local_finish(false, DKS_OTA_LOCAL_TRANSPORT_BLE, DKS_OTA_LOCAL_TRANSPORT_BLE, true,
                                                 1024U, 1024U));

    /* Transport ownership mismatch */
    TEST_ASSERT_EQUAL(
        DKS_OTA_ERR_TRANSPORT_MISMATCH,
        dks_ota_check_local_write(true, DKS_OTA_LOCAL_TRANSPORT_BLE, DKS_OTA_LOCAL_TRANSPORT_LAN, 0U, 0U, 16U, 1024U));
    TEST_ASSERT_EQUAL(
        DKS_OTA_ERR_TRANSPORT_MISMATCH,
        dks_ota_check_local_write(true, DKS_OTA_LOCAL_TRANSPORT_LAN, DKS_OTA_LOCAL_TRANSPORT_BLE, 0U, 0U, 16U, 1024U));
    TEST_ASSERT_EQUAL(
        DKS_OTA_ERR_TRANSPORT_MISMATCH,
        dks_ota_check_local_finish(true, DKS_OTA_LOCAL_TRANSPORT_BLE, DKS_OTA_LOCAL_TRANSPORT_LAN, true, 1024U, 1024U));
    TEST_ASSERT_EQUAL_STRING("transport_mismatch", dks_ota_err_code(DKS_OTA_ERR_TRANSPORT_MISMATCH));

    /* Offset mismatch */
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_OFFSET_MISMATCH,
                      dks_ota_check_local_write(true, DKS_OTA_LOCAL_TRANSPORT_LAN, DKS_OTA_LOCAL_TRANSPORT_LAN, 64U,
                                                32U, 16U, 1024U));
    TEST_ASSERT_EQUAL_STRING("offset_mismatch", dks_ota_err_code(DKS_OTA_ERR_OFFSET_MISMATCH));

    /* Zero-length, overflow past total, and written > total */
    TEST_ASSERT_EQUAL(
        DKS_OTA_ERR_INVALID_SIZE,
        dks_ota_check_local_write(true, DKS_OTA_LOCAL_TRANSPORT_LAN, DKS_OTA_LOCAL_TRANSPORT_LAN, 32U, 32U, 0U, 1024U));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_SIZE,
                      dks_ota_check_local_write(true, DKS_OTA_LOCAL_TRANSPORT_LAN, DKS_OTA_LOCAL_TRANSPORT_LAN, 1000U,
                                                1000U, 25U, 1024U));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_SIZE,
                      dks_ota_check_local_write(true, DKS_OTA_LOCAL_TRANSPORT_LAN, DKS_OTA_LOCAL_TRANSPORT_LAN, 1000U,
                                                1000U, SIZE_MAX, 1024U));
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INVALID_SIZE,
                      dks_ota_check_local_write(true, DKS_OTA_LOCAL_TRANSPORT_LAN, DKS_OTA_LOCAL_TRANSPORT_LAN, 2000U,
                                                2000U, 1U, 1024U));

    /* Valid write */
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_check_local_write(true, DKS_OTA_LOCAL_TRANSPORT_BLE,
                                                            DKS_OTA_LOCAL_TRANSPORT_BLE, 512U, 512U, 512U, 1024U));

    /* Incomplete finish (!ota_begun or short written) */
    TEST_ASSERT_EQUAL(DKS_OTA_ERR_INCOMPLETE,
                      dks_ota_check_local_finish(true, DKS_OTA_LOCAL_TRANSPORT_BLE, DKS_OTA_LOCAL_TRANSPORT_BLE, false,
                                                 1024U, 1024U));
    TEST_ASSERT_EQUAL(
        DKS_OTA_ERR_INCOMPLETE,
        dks_ota_check_local_finish(true, DKS_OTA_LOCAL_TRANSPORT_BLE, DKS_OTA_LOCAL_TRANSPORT_BLE, true, 1023U, 1024U));
    TEST_ASSERT_EQUAL_STRING("incomplete", dks_ota_err_code(DKS_OTA_ERR_INCOMPLETE));

    /* Valid finish */
    TEST_ASSERT_EQUAL(DKS_OTA_OK, dks_ota_check_local_finish(true, DKS_OTA_LOCAL_TRANSPORT_BLE,
                                                             DKS_OTA_LOCAL_TRANSPORT_BLE, true, 1024U, 1024U));
}

void register_ota_policy_tests(void)
{
    RUN_TEST(test_ota_variant_validation);
    RUN_TEST(test_ota_check_app_desc_cases);
    RUN_TEST(test_ota_release_id_and_url_build);
    RUN_TEST(test_ota_http_status_sha_size_and_guards);
    RUN_TEST(test_ota_progress_throttle_and_abort);
    RUN_TEST(test_ota_pq_sig_validation);
    RUN_TEST(test_ota_local_transport_and_ble_auth);
    RUN_TEST(test_ota_local_begin_guards);
    RUN_TEST(test_ota_local_write_and_finish_guards);
}

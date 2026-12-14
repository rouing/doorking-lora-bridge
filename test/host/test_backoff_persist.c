#include "dks_backoff_persist.h"
#include "unity.h"

#include <string.h>

static void test_backoff_persist_roundtrip_and_min_wait(void)
{
    uint32_t h1 = dks_backoff_persist_url_hash("wss://bridge.example.com/api/bridge/v1");
    uint32_t h2 = dks_backoff_persist_url_hash("wss://other.example.com/api/bridge/v1");
    TEST_ASSERT_NOT_EQUAL(0U, h1);
    TEST_ASSERT_NOT_EQUAL(h1, h2);

    dks_backoff_rtc_record_t rec;
    TEST_ASSERT_TRUE(dks_backoff_persist_encode(h1, 3600U, 90U, &rec));

    uint32_t wait_s = 0U;
    uint32_t btn_s = 0U;
    TEST_ASSERT_TRUE(dks_backoff_persist_decode(&rec, h1, &wait_s, &btn_s));
    TEST_ASSERT_EQUAL_UINT32(3600U, wait_s);
    TEST_ASSERT_EQUAL_UINT32(90U, btn_s);

    /* Different serverUrl hash must be rejected */
    TEST_ASSERT_FALSE(dks_backoff_persist_decode(&rec, h2, &wait_s, &btn_s));
    TEST_ASSERT_EQUAL_UINT32(0U, wait_s);
    TEST_ASSERT_EQUAL_UINT32(0U, btn_s);

    /* Wait-start persistence policy (AD-23) */
    TEST_ASSERT_TRUE(dks_backoff_should_persist(1800U, true));
    TEST_ASSERT_FALSE(dks_backoff_should_persist(1799U, true));
    TEST_ASSERT_FALSE(dks_backoff_should_persist(3600U, false));

    /* Remaining wait < 1800 s from an already-persisted wait must preserve exact remaining time */
    TEST_ASSERT_TRUE(dks_backoff_persist_encode(h1, 1799U, 150U, &rec));
    TEST_ASSERT_TRUE(dks_backoff_persist_decode(&rec, h1, &wait_s, &btn_s));
    TEST_ASSERT_EQUAL_UINT32(1799U, wait_s);
    TEST_ASSERT_EQUAL_UINT32(120U, btn_s); /* Clamped to 120s */

    TEST_ASSERT_TRUE(dks_backoff_persist_encode(h1, 10U, 0U, &rec));
    TEST_ASSERT_TRUE(dks_backoff_persist_decode(&rec, h1, &wait_s, &btn_s));
    TEST_ASSERT_EQUAL_UINT32(10U, wait_s);
    TEST_ASSERT_EQUAL_UINT32(0U, btn_s);
}

static void test_backoff_persist_corruption_and_clear(void)
{
    uint32_t h = dks_backoff_persist_url_hash("wss://bridge.example.com/api/bridge/v1");
    dks_backoff_rtc_record_t rec;
    TEST_ASSERT_TRUE(dks_backoff_persist_encode(h, 1800U, 45U, &rec));

    /* Corrupt payload */
    rec.wait_remaining_s ^= 1U;
    uint32_t wait_s = 99U;
    uint32_t btn_s = 99U;
    TEST_ASSERT_FALSE(dks_backoff_persist_decode(&rec, h, &wait_s, &btn_s));
    TEST_ASSERT_EQUAL_UINT32(0U, wait_s);
    TEST_ASSERT_EQUAL_UINT32(0U, btn_s);

    /* Clear */
    TEST_ASSERT_TRUE(dks_backoff_persist_encode(h, 1800U, 45U, &rec));
    dks_backoff_persist_clear(&rec);
    TEST_ASSERT_FALSE(dks_backoff_persist_decode(&rec, h, &wait_s, &btn_s));
}

void register_backoff_persist_tests(void)
{
    RUN_TEST(test_backoff_persist_roundtrip_and_min_wait);
    RUN_TEST(test_backoff_persist_corruption_and_clear);
}

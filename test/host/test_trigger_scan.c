#include "dks_trigger_scan.h"
#include "unity.h"

static void test_trigger_single_chunk(void)
{
    dks_trigger_scan_t s;
    dks_trigger_reset(&s);
    const uint8_t msg[] = "hello+++\r\nworld";
    TEST_ASSERT_TRUE(dks_trigger_feed(&s, msg, sizeof(msg) - 1));
}

static void test_trigger_split_across_chunks(void)
{
    dks_trigger_scan_t s;
    dks_trigger_reset(&s);
    const uint8_t p1[] = "++";
    const uint8_t p2[] = "+\r";
    const uint8_t p3[] = "\n";
    TEST_ASSERT_FALSE(dks_trigger_feed(&s, p1, 2));
    TEST_ASSERT_FALSE(dks_trigger_feed(&s, p2, 2));
    TEST_ASSERT_TRUE(dks_trigger_feed(&s, p3, 1));
}

static void test_trigger_overlapping_pluses(void)
{
    dks_trigger_scan_t s;
    dks_trigger_reset(&s);
    const uint8_t msg[] = "++++\r\n";
    TEST_ASSERT_TRUE(dks_trigger_feed(&s, msg, sizeof(msg) - 1));
}

static void test_trigger_reset_clears_partial(void)
{
    dks_trigger_scan_t s;
    dks_trigger_reset(&s);
    const uint8_t p1[] = "+++";
    const uint8_t p2[] = "\r\n";
    TEST_ASSERT_FALSE(dks_trigger_feed(&s, p1, 3));
    dks_trigger_reset(&s);
    TEST_ASSERT_FALSE(dks_trigger_feed(&s, p2, 2));
}

static void test_trigger_rejects_incomplete_or_null(void)
{
    dks_trigger_scan_t s;
    dks_trigger_reset(&s);
    const uint8_t lf_only[] = "+++\n";
    const uint8_t two_plus[] = "++\r\n";
    TEST_ASSERT_FALSE(dks_trigger_feed(&s, lf_only, sizeof(lf_only) - 1));
    TEST_ASSERT_FALSE(dks_trigger_feed(&s, two_plus, sizeof(two_plus) - 1));
    TEST_ASSERT_FALSE(dks_trigger_feed(NULL, lf_only, 4));
    TEST_ASSERT_FALSE(dks_trigger_feed(&s, NULL, 4));
    TEST_ASSERT_FALSE(dks_trigger_feed(&s, lf_only, 0));
}

void register_trigger_scan_tests(void)
{
    RUN_TEST(test_trigger_single_chunk);
    RUN_TEST(test_trigger_split_across_chunks);
    RUN_TEST(test_trigger_overlapping_pluses);
    RUN_TEST(test_trigger_reset_clears_partial);
    RUN_TEST(test_trigger_rejects_incomplete_or_null);
}

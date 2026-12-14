#include "dks_backoff.h"
#include "unity.h"

static uint32_t fixed_rng(void *ctx)
{
    return *(const uint32_t *)ctx;
}

static void test_backoff_close_codes(void)
{
    uint32_t exp_s = 16;
    uint32_t r = 0;

    TEST_ASSERT_EQUAL_UINT32(1, dks_backoff_compute(1000, 0, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(DKS_BACKOFF_MIN_S, exp_s);

    r = 0;
    TEST_ASSERT_EQUAL_UINT32(2, dks_backoff_compute(1001, 0, &exp_s, fixed_rng, &r));
    r = 8;
    TEST_ASSERT_EQUAL_UINT32(10, dks_backoff_compute(1012, 0, &exp_s, fixed_rng, &r));

    TEST_ASSERT_EQUAL_UINT32(60, dks_backoff_compute(1008, 0, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(60, dks_backoff_compute(1009, 0, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(60, dks_backoff_compute(1013, 0, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(60, dks_backoff_compute(4009, 0, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(300, dks_backoff_compute(4001, 0, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(30, dks_backoff_compute(4002, 0, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(3600, dks_backoff_compute(4003, 0, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(300, dks_backoff_compute(4004, 0, &exp_s, fixed_rng, &r));
}

static void test_backoff_http_statuses(void)
{
    uint32_t exp_s = 32;
    uint32_t r = 0;

    TEST_ASSERT_EQUAL_UINT32(1800, dks_backoff_compute(0, 301, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(1800, dks_backoff_compute(0, 302, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(1800, dks_backoff_compute(0, 308, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(300, dks_backoff_compute(0, 400, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(1800, dks_backoff_compute(0, 403, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(1800, dks_backoff_compute(0, 404, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(60, dks_backoff_compute(0, 429, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(60, dks_backoff_compute(0, 503, &exp_s, fixed_rng, &r));
    TEST_ASSERT_EQUAL_UINT32(DKS_BACKOFF_MIN_S, exp_s);
}

static void test_backoff_exponential_and_jitter(void)
{
    uint32_t exp_s = DKS_BACKOFF_MIN_S;
    uint32_t r_mid = 20; /* 80 + 20 = 100% */

    TEST_ASSERT_EQUAL_UINT32(1, dks_backoff_compute(0, 0, &exp_s, fixed_rng, &r_mid));
    TEST_ASSERT_EQUAL_UINT32(2, exp_s);
    TEST_ASSERT_EQUAL_UINT32(2, dks_backoff_compute(0, 0, &exp_s, fixed_rng, &r_mid));
    TEST_ASSERT_EQUAL_UINT32(4, exp_s);
    TEST_ASSERT_EQUAL_UINT32(4, dks_backoff_compute(0, 0, &exp_s, fixed_rng, &r_mid));
    TEST_ASSERT_EQUAL_UINT32(8, exp_s);
    TEST_ASSERT_EQUAL_UINT32(8, dks_backoff_compute(0, 0, &exp_s, fixed_rng, &r_mid));
    TEST_ASSERT_EQUAL_UINT32(16, exp_s);
    TEST_ASSERT_EQUAL_UINT32(16, dks_backoff_compute(0, 0, &exp_s, fixed_rng, &r_mid));
    TEST_ASSERT_EQUAL_UINT32(32, exp_s);
    TEST_ASSERT_EQUAL_UINT32(32, dks_backoff_compute(0, 0, &exp_s, fixed_rng, &r_mid));
    TEST_ASSERT_EQUAL_UINT32(60, exp_s);

    uint32_t r_low = 0;   /* 80% of 60 = 48 */
    uint32_t r_high = 40; /* 120% of 60 = 72 */
    TEST_ASSERT_EQUAL_UINT32(48, dks_backoff_compute(0, 0, &exp_s, fixed_rng, &r_low));
    TEST_ASSERT_EQUAL_UINT32(60, exp_s);
    TEST_ASSERT_EQUAL_UINT32(72, dks_backoff_compute(0, 0, &exp_s, fixed_rng, &r_high));
}

void register_backoff_tests(void)
{
    RUN_TEST(test_backoff_close_codes);
    RUN_TEST(test_backoff_http_statuses);
    RUN_TEST(test_backoff_exponential_and_jitter);
}

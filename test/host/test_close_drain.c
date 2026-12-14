#include "dks_close_drain.h"
#include "unity.h"

static void test_close_drain_4000ms_and_timeout_drop(void)
{
    dks_close_drain_t d;
    dks_close_drain_init(&d);

    int64_t t0 = 1000000LL;
    TEST_ASSERT_FALSE(dks_close_drain_should_drop(&d, t0, true));

    dks_close_drain_start(&d, t0);
    TEST_ASSERT_FALSE(dks_close_drain_should_drop(&d, t0 + 3999999LL, false));
    TEST_ASSERT_TRUE(dks_close_drain_should_drop(&d, t0 + 4000000LL, false));

    /* First write timeout after close drops the rest */
    dks_close_drain_start(&d, t0);
    TEST_ASSERT_FALSE(dks_close_drain_should_drop(&d, t0 + 100000LL, false));
    TEST_ASSERT_TRUE(dks_close_drain_should_drop(&d, t0 + 200000LL, true));
    TEST_ASSERT_TRUE(dks_close_drain_should_drop(&d, t0 + 200001LL, false));
}

void register_close_drain_tests(void)
{
    RUN_TEST(test_close_drain_4000ms_and_timeout_drop);
}

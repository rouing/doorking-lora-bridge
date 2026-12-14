#include "dks_credit_pacer.h"
#include "unity.h"

static void test_credit_pacer_200ms_and_zero_rule(void)
{
    dks_credit_pacer_t p;
    dks_credit_pacer_init(&p);

    int64_t t = 1000000LL;
    dks_credit_pacer_on_session_open(&p, 7U, t);

    /* Write with remaining bytes > 0: due at t + 200ms */
    dks_credit_pacer_on_write(&p, 7U, 512U, 1024U, t + 10000LL);
    uint32_t sid = 0;
    uint32_t written = 0;
    int64_t next_due = 0;

    TEST_ASSERT_FALSE(dks_credit_pacer_poll(&p, 1024U, t + 199999LL, &sid, &written, &next_due));
    TEST_ASSERT_EQUAL_INT64(t + DKS_CREDIT_INTERVAL_US, next_due);

    TEST_ASSERT_TRUE(dks_credit_pacer_poll(&p, 1024U, t + 200000LL, &sid, &written, &next_due));
    TEST_ASSERT_EQUAL_UINT32(7U, sid);
    TEST_ASSERT_EQUAL_UINT32(512U, written);
    TEST_ASSERT_EQUAL_INT64(t + 400000LL, next_due);

    /* Reach zero only 50 ms after last credit -> deferred to 100 ms min gap */
    int64_t t_last = t + 200000LL;
    dks_credit_pacer_on_write(&p, 7U, 1536U, 0U, t_last + 50000LL);
    TEST_ASSERT_FALSE(dks_credit_pacer_poll(&p, 0U, t_last + 99999LL, &sid, &written, &next_due));
    TEST_ASSERT_EQUAL_INT64(t_last + DKS_CREDIT_MIN_GAP_US, next_due);

    TEST_ASSERT_TRUE(dks_credit_pacer_poll(&p, 0U, t_last + 100000LL, &sid, &written, &next_due));
    TEST_ASSERT_EQUAL_UINT32(1536U, written);
    TEST_ASSERT_EQUAL_INT64(INT64_MAX, next_due);

    /* Reach zero >= 100 ms after last credit -> immediate */
    int64_t t2 = t_last + 100000LL;
    dks_credit_pacer_on_write(&p, 7U, 2048U, 0U, t2 + 120000LL);
    TEST_ASSERT_TRUE(dks_credit_pacer_poll(&p, 0U, t2 + 120000LL, &sid, &written, &next_due));
    TEST_ASSERT_EQUAL_UINT32(2048U, written);

    dks_credit_pacer_on_session_close(&p);
    TEST_ASSERT_EQUAL_INT64(INT64_MAX, dks_credit_pacer_next_due_us(&p, 0U));
}

void register_credit_pacer_tests(void)
{
    RUN_TEST(test_credit_pacer_200ms_and_zero_rule);
}

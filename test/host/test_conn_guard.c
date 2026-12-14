#include "dks_conn_guard.h"
#include "unity.h"

static void test_conn_guard_challenge_and_welcome_order(void)
{
    dks_conn_guard_t g;
    dks_conn_guard_reset(&g);

    TEST_ASSERT_FALSE(dks_conn_guard_can_send_app_msg(&g));
    TEST_ASSERT_FALSE(dks_conn_guard_can_sync_clock(&g));

    /* welcome before auth must be ignored */
    TEST_ASSERT_FALSE(dks_conn_guard_on_welcome(&g));
    TEST_ASSERT_FALSE(dks_conn_guard_can_send_app_msg(&g));

    /* only first challenge is accepted */
    TEST_ASSERT_TRUE(dks_conn_guard_on_challenge(&g));
    TEST_ASSERT_FALSE(dks_conn_guard_on_challenge(&g));

    /* welcome still ignored until auth_sent */
    TEST_ASSERT_FALSE(dks_conn_guard_on_welcome(&g));

    dks_conn_guard_on_auth_sent(&g);
    TEST_ASSERT_TRUE(dks_conn_guard_on_welcome(&g));
    TEST_ASSERT_TRUE(dks_conn_guard_can_send_app_msg(&g));
    TEST_ASSERT_TRUE(dks_conn_guard_can_sync_clock(&g));

    dks_conn_guard_reset(&g);
    TEST_ASSERT_FALSE(dks_conn_guard_can_send_app_msg(&g));
    TEST_ASSERT_TRUE(dks_conn_guard_on_challenge(&g));
}

static void test_button_press_is_fresh_120s_boundary(void)
{
    TEST_ASSERT_FALSE(dks_button_press_is_fresh(0LL, 1000LL));
    TEST_ASSERT_FALSE(dks_button_press_is_fresh(-5LL, 1000LL));
    TEST_ASSERT_FALSE(dks_button_press_is_fresh(2000LL, 1000LL));
    TEST_ASSERT_TRUE(dks_button_press_is_fresh(1000LL, 1000LL));
    TEST_ASSERT_TRUE(dks_button_press_is_fresh(1000LL, 1000LL + 120000000LL));
    TEST_ASSERT_FALSE(dks_button_press_is_fresh(1000LL, 1000LL + 120000001LL));
}

void register_conn_guard_tests(void)
{
    RUN_TEST(test_conn_guard_challenge_and_welcome_order);
    RUN_TEST(test_button_press_is_fresh_120s_boundary);
}

#include "dks_trial.h"
#include "unity.h"

static void test_trial_commit_within_300s(void)
{
    dks_trial_state_t st = {0};
    TEST_ASSERT_EQUAL_STRING("none", dks_trial_last_change_str(st.last_change));

    dks_trial_begin(&st);
    TEST_ASSERT_TRUE(st.active);

    dks_trial_on_boot(&st, 10);
    TEST_ASSERT_FALSE(dks_trial_should_revert(&st, 309));
    TEST_ASSERT_TRUE(dks_trial_on_welcome(&st));
    TEST_ASSERT_FALSE(st.active);
    TEST_ASSERT_EQUAL_INT(DKS_TRIAL_CHG_COMMITTED, st.last_change);
    TEST_ASSERT_EQUAL_STRING("committed", dks_trial_last_change_str(st.last_change));
    TEST_ASSERT_FALSE(dks_trial_should_revert(&st, 1000));
}

static void test_trial_revert_after_300s(void)
{
    dks_trial_state_t st = {0};
    dks_trial_begin(&st);
    dks_trial_on_boot(&st, 0);

    TEST_ASSERT_FALSE(dks_trial_should_revert(&st, 299));
    TEST_ASSERT_TRUE(dks_trial_should_revert(&st, 300));
    TEST_ASSERT_TRUE(dks_trial_on_revert(&st));
    TEST_ASSERT_FALSE(st.active);
    TEST_ASSERT_EQUAL_INT(DKS_TRIAL_CHG_REVERTED, st.last_change);
    TEST_ASSERT_EQUAL_STRING("reverted", dks_trial_last_change_str(st.last_change));
    TEST_ASSERT_FALSE(dks_trial_on_revert(&st));
}

static void test_trial_power_loss_resets_window(void)
{
    dks_trial_state_t st = {0};
    dks_trial_begin(&st);
    dks_trial_on_boot(&st, 0);
    TEST_ASSERT_FALSE(dks_trial_should_revert(&st, 250));

    /* Power loss -> fresh boot at uptime 5 resets the 300s window */
    dks_trial_on_boot(&st, 5);
    TEST_ASSERT_FALSE(dks_trial_should_revert(&st, 304));
    TEST_ASSERT_TRUE(dks_trial_should_revert(&st, 305));
}

static void test_trial_local_change_clears_without_revert(void)
{
    dks_trial_state_t st = {0};
    dks_trial_begin(&st);
    dks_trial_on_boot(&st, 0);
    dks_trial_clear_local(&st);

    TEST_ASSERT_FALSE(st.active);
    TEST_ASSERT_EQUAL_INT(DKS_TRIAL_CHG_NONE, st.last_change);
    TEST_ASSERT_FALSE(dks_trial_should_revert(&st, 500));
    TEST_ASSERT_FALSE(dks_trial_on_welcome(&st));
}

void register_trial_tests(void)
{
    RUN_TEST(test_trial_commit_within_300s);
    RUN_TEST(test_trial_revert_after_300s);
    RUN_TEST(test_trial_power_loss_resets_window);
    RUN_TEST(test_trial_local_change_clears_without_revert);
}

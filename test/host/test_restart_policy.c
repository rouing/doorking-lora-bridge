#include "dks_restart_policy.h"
#include "unity.h"

static void test_restart_policy_table(void)
{
    /* COMMAND */
    TEST_ASSERT_EQUAL(DKS_RESTART_PROCEED,
                      dks_restart_decide(DKS_RESTART_COMMAND, DKS_PORT_FREE));
    TEST_ASSERT_EQUAL(DKS_RESTART_REFUSE_SESSION_OPEN,
                      dks_restart_decide(DKS_RESTART_COMMAND, DKS_PORT_SESSION));
    TEST_ASSERT_EQUAL(DKS_RESTART_REFUSE_BUSY,
                      dks_restart_decide(DKS_RESTART_COMMAND, DKS_PORT_RCT));

    /* TIMER */
    TEST_ASSERT_EQUAL(DKS_RESTART_PROCEED,
                      dks_restart_decide(DKS_RESTART_TIMER, DKS_PORT_FREE));
    TEST_ASSERT_EQUAL(DKS_RESTART_WAIT_RCT,
                      dks_restart_decide(DKS_RESTART_TIMER, DKS_PORT_SESSION));
    TEST_ASSERT_EQUAL(DKS_RESTART_WAIT_RCT,
                      dks_restart_decide(DKS_RESTART_TIMER, DKS_PORT_RCT));

    /* LOCAL_RESET */
    TEST_ASSERT_EQUAL(DKS_RESTART_PROCEED,
                      dks_restart_decide(DKS_RESTART_LOCAL_RESET, DKS_PORT_FREE));
    TEST_ASSERT_EQUAL(DKS_RESTART_PROCEED,
                      dks_restart_decide(DKS_RESTART_LOCAL_RESET, DKS_PORT_SESSION));
    TEST_ASSERT_EQUAL(DKS_RESTART_WAIT_RCT,
                      dks_restart_decide(DKS_RESTART_LOCAL_RESET, DKS_PORT_RCT));
}

static void test_restart_refusal_codes(void)
{
    TEST_ASSERT_EQUAL_STRING("session_open",
                             dks_restart_refusal_code(DKS_RESTART_REFUSE_SESSION_OPEN));
    TEST_ASSERT_EQUAL_STRING("busy",
                             dks_restart_refusal_code(DKS_RESTART_REFUSE_BUSY));
    TEST_ASSERT_NULL(dks_restart_refusal_code(DKS_RESTART_PROCEED));
    TEST_ASSERT_NULL(dks_restart_refusal_code(DKS_RESTART_WAIT_RCT));
}

void register_restart_policy_tests(void)
{
    RUN_TEST(test_restart_policy_table);
    RUN_TEST(test_restart_refusal_codes);
}

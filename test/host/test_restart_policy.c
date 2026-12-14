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

static void test_pending_verify_rollback_deadline(void)
{
    dks_rollback_deadline_t d;
    bool should_rb = false;

    /* Not pending -> never expires */
    dks_rollback_deadline_init(&d, false, 1000ULL);
    TEST_ASSERT_FALSE(dks_rollback_deadline_expired(&d, 1000ULL + DKS_OTA_ROLLBACK_DEADLINE_MS + 1000ULL));
    TEST_ASSERT_EQUAL(DKS_RESTART_PROCEED,
                      dks_rollback_deadline_decide(&d, 1000ULL + DKS_OTA_ROLLBACK_DEADLINE_MS, DKS_PORT_FREE, &should_rb));
    TEST_ASSERT_FALSE(should_rb);

    /* Pending -> expires at 30 minutes (1800000 ms), waits for session/RCT per AD-38 */
    dks_rollback_deadline_init(&d, true, 5000ULL);
    TEST_ASSERT_FALSE(dks_rollback_deadline_expired(&d, 5000ULL + DKS_OTA_ROLLBACK_DEADLINE_MS - 1ULL));
    TEST_ASSERT_TRUE(dks_rollback_deadline_expired(&d, 5000ULL + DKS_OTA_ROLLBACK_DEADLINE_MS));

    TEST_ASSERT_EQUAL(DKS_RESTART_WAIT_RCT,
                      dks_rollback_deadline_decide(&d, 5000ULL + DKS_OTA_ROLLBACK_DEADLINE_MS, DKS_PORT_SESSION, &should_rb));
    TEST_ASSERT_FALSE(should_rb);

    TEST_ASSERT_EQUAL(DKS_RESTART_WAIT_RCT,
                      dks_rollback_deadline_decide(&d, 5000ULL + DKS_OTA_ROLLBACK_DEADLINE_MS, DKS_PORT_RCT, &should_rb));
    TEST_ASSERT_FALSE(should_rb);

    TEST_ASSERT_EQUAL(DKS_RESTART_PROCEED,
                      dks_rollback_deadline_decide(&d, 5000ULL + DKS_OTA_ROLLBACK_DEADLINE_MS, DKS_PORT_FREE, &should_rb));
    TEST_ASSERT_TRUE(should_rb);

    /* Cancelled on first welcome */
    dks_rollback_deadline_on_welcome(&d);
    TEST_ASSERT_FALSE(dks_rollback_deadline_expired(&d, 5000ULL + DKS_OTA_ROLLBACK_DEADLINE_MS + 60000ULL));
    TEST_ASSERT_EQUAL(DKS_RESTART_PROCEED,
                      dks_rollback_deadline_decide(&d, 5000ULL + DKS_OTA_ROLLBACK_DEADLINE_MS + 60000ULL, DKS_PORT_FREE, &should_rb));
    TEST_ASSERT_FALSE(should_rb);
}

void register_restart_policy_tests(void)
{
    RUN_TEST(test_restart_policy_table);
    RUN_TEST(test_restart_refusal_codes);
    RUN_TEST(test_pending_verify_rollback_deadline);
}

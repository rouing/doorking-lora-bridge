#include "dks_bt_policy.h"
#include "unity.h"

static void test_bt_unlinked_always_on(void)
{
    dks_bt_policy_t p;
    dks_bt_policy_init(&p, false, 0U);
    TEST_ASSERT_TRUE(p.ble_active);
    TEST_ASSERT_EQUAL_STRING("unlinked", dks_bt_reason_str(p.reason));

    /* Even when WS connects (before local_user_set), unlinked stays on */
    dks_bt_action_t a = dks_bt_policy_set_ws_connected(&p, true, false, 10U);
    TEST_ASSERT_TRUE(a.adv_enabled);
    TEST_ASSERT_FALSE(a.should_stop_adv);
    TEST_ASSERT_EQUAL_STRING("unlinked", a.ble_reason);

    dks_bt_action_t m_act;
    TEST_ASSERT_EQUAL_INT(DKS_BT_MANUAL_IGNORED_UNLINKED,
                          dks_bt_policy_manual_start(&p, 20U, &m_act));
    TEST_ASSERT_TRUE(m_act.adv_enabled);
}

static void test_bt_linked_connected_off_and_offline_600s(void)
{
    dks_bt_policy_t p;
    dks_bt_policy_init(&p, true, 0U);
    TEST_ASSERT_FALSE(p.ble_active);
    TEST_ASSERT_NULL(dks_bt_reason_str(p.reason));

    /* Connected to server -> off, manual start ignored */
    dks_bt_action_t a = dks_bt_policy_set_ws_connected(&p, true, false, 10U);
    TEST_ASSERT_FALSE(a.adv_enabled);
    dks_bt_action_t m_act;
    TEST_ASSERT_EQUAL_INT(DKS_BT_MANUAL_IGNORED_CONNECTED,
                          dks_bt_policy_manual_start(&p, 20U, &m_act));

    /* Disconnect at t = 100 -> 599 s offline still off, 600 s starts advertising */
    a = dks_bt_policy_set_ws_connected(&p, false, false, 100U);
    TEST_ASSERT_FALSE(a.adv_enabled);

    a = dks_bt_policy_tick(&p, false, 699U);
    TEST_ASSERT_FALSE(a.adv_enabled);
    TEST_ASSERT_FALSE(a.should_start_adv);

    a = dks_bt_policy_tick(&p, false, 700U);
    TEST_ASSERT_TRUE(a.adv_enabled);
    TEST_ASSERT_TRUE(a.should_start_adv);
    TEST_ASSERT_EQUAL_STRING("offline", a.ble_reason);
}

static void test_bt_manual_start_and_welcome_30s_grace(void)
{
    dks_bt_policy_t p;
    dks_bt_policy_init(&p, true, 0U);

    /* Offline manual start (console `ble start` or external button) */
    dks_bt_action_t a;
    TEST_ASSERT_EQUAL_INT(DKS_BT_MANUAL_STARTED,
                          dks_bt_policy_manual_start(&p, 50U, &a));
    TEST_ASSERT_TRUE(a.adv_enabled);
    TEST_ASSERT_TRUE(a.should_start_adv);
    TEST_ASSERT_EQUAL_STRING("manual", a.ble_reason);

    /* Welcome arrives at t = 100 with no active BLE session -> 30 s grace */
    a = dks_bt_policy_set_ws_connected(&p, true, false, 100U);
    TEST_ASSERT_TRUE(a.adv_enabled);
    TEST_ASSERT_FALSE(a.should_stop_adv);

    a = dks_bt_policy_tick(&p, false, 129U);
    TEST_ASSERT_TRUE(a.adv_enabled);
    TEST_ASSERT_FALSE(a.should_stop_adv);

    a = dks_bt_policy_tick(&p, false, 130U);
    TEST_ASSERT_FALSE(a.adv_enabled);
    TEST_ASSERT_TRUE(a.should_stop_adv);
    TEST_ASSERT_NULL(a.ble_reason);
}

static void test_bt_welcome_active_session_grace_and_reset_to_unlinked(void)
{
    dks_bt_policy_t p;
    dks_bt_policy_init(&p, true, 0U);

    /* Start after 600 s offline */
    dks_bt_action_t a = dks_bt_policy_tick(&p, false, 600U);
    TEST_ASSERT_TRUE(a.adv_enabled);

    /* Welcome arrives at t = 610 while BLE Security 2 session is active */
    a = dks_bt_policy_set_ws_connected(&p, true, true, 610U);
    TEST_ASSERT_TRUE(a.adv_enabled);

    /* Session still active at t = 615 -> stays on */
    a = dks_bt_policy_tick(&p, true, 615U);
    TEST_ASSERT_TRUE(a.adv_enabled);

    /* Session closes at t = 618 -> stops immediately */
    a = dks_bt_policy_tick(&p, false, 618U);
    TEST_ASSERT_FALSE(a.adv_enabled);
    TEST_ASSERT_TRUE(a.should_stop_adv);

    /* Reset settings (linked: 1 -> 0) -> immediately starts advertising ("unlinked") */
    a = dks_bt_policy_set_linked(&p, false, false, 700U);
    TEST_ASSERT_TRUE(a.adv_enabled);
    TEST_ASSERT_TRUE(a.should_start_adv);
    TEST_ASSERT_EQUAL_STRING("unlinked", a.ble_reason);
}

void register_bt_policy_tests(void)
{
    RUN_TEST(test_bt_unlinked_always_on);
    RUN_TEST(test_bt_linked_connected_off_and_offline_600s);
    RUN_TEST(test_bt_manual_start_and_welcome_30s_grace);
    RUN_TEST(test_bt_welcome_active_session_grace_and_reset_to_unlinked);
}

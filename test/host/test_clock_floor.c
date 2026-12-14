#include "dks_clock_floor.h"
#include "unity.h"

static void test_boot_max_build_and_floor(void)
{
    TEST_ASSERT_EQUAL_INT64(1797206400LL, dks_clock_at_boot(1797206400LL, 0LL));
    TEST_ASSERT_EQUAL_INT64(1800000000LL, dks_clock_at_boot(1797206400LL, 1800000000LL));
    TEST_ASSERT_EQUAL_INT64(1797206400LL, dks_clock_at_boot(1797206400LL, 1790000000LL));
    TEST_ASSERT_EQUAL_INT64(100LL, dks_clock_at_boot(100LL, -50LL));
    TEST_ASSERT_EQUAL_INT64(100LL, dks_clock_at_boot(-50LL, 100LL));
    TEST_ASSERT_EQUAL_INT64(0LL, dks_clock_at_boot(-10LL, -20LL));
}

static void test_utc_to_epoch_known_dates(void)
{
    TEST_ASSERT_EQUAL_INT64(0LL, dks_clock_utc_to_epoch(1970, 1, 1, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT64(1709210096LL, dks_clock_utc_to_epoch(2024, 2, 29, 12, 34, 56));
    TEST_ASSERT_EQUAL_INT64(1797206400LL, dks_clock_utc_to_epoch(2026, 12, 14, 0, 0, 0));

    TEST_ASSERT_EQUAL_INT64(-1LL, dks_clock_utc_to_epoch(2025, 2, 29, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT64(-1LL, dks_clock_utc_to_epoch(2026, 4, 31, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT64(-1LL, dks_clock_utc_to_epoch(2100, 2, 29, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT64(-1LL, dks_clock_utc_to_epoch(1969, 12, 31, 23, 59, 59));
    TEST_ASSERT_EQUAL_INT64(-1LL, dks_clock_utc_to_epoch(2026, 0, 1, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT64(-1LL, dks_clock_utc_to_epoch(2026, 13, 1, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT64(-1LL, dks_clock_utc_to_epoch(2026, 1, 0, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT64(-1LL, dks_clock_utc_to_epoch(2026, 1, 32, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT64(-1LL, dks_clock_utc_to_epoch(2026, 1, 1, -1, 0, 0));
    TEST_ASSERT_EQUAL_INT64(-1LL, dks_clock_utc_to_epoch(2026, 1, 1, 24, 0, 0));
    TEST_ASSERT_EQUAL_INT64(-1LL, dks_clock_utc_to_epoch(2026, 1, 1, 0, 60, 0));
    TEST_ASSERT_EQUAL_INT64(-1LL, dks_clock_utc_to_epoch(2026, 1, 1, 0, 0, 61));
}

static void test_clock_never_moves_backwards(void)
{
    int64_t now_s = 1800000000LL;
    int64_t leaf_not_after = now_s + 30LL * 86400LL;
    dks_clock_state_t st = {
        .saved_floor = now_s,
    };

    dks_clock_action_t act = dks_clock_after_welcome(&st, now_s, 10LL, now_s - 5000LL, leaf_not_after);
    TEST_ASSERT_FALSE(act.set_clock);
    TEST_ASSERT_FALSE(act.write_floor);
    TEST_ASSERT_EQUAL_INT64(now_s, st.saved_floor);
}

static void test_clock_seven_day_step_cap_and_24h_spacing(void)
{
    int64_t now_s = 1800000000LL;
    int64_t server_s = now_s + 30LL * 86400LL;
    int64_t leaf_not_after = now_s + 90LL * 86400LL;
    dks_clock_state_t st = {
        .saved_floor = now_s,
        .floor_written = true,
        .last_floor_write_uptime_s = 0,
    };

    /* 10 sign-ins within 1 hour move clock ONCE and write initial baseline floor ONCE */
    for (int i = 0; i < 10; i++) {
        int64_t uptime_s = 100LL + (int64_t)i * 300LL;
        dks_clock_action_t act = dks_clock_after_welcome(&st, now_s, uptime_s, server_s, leaf_not_after);
        if (i == 0) {
            TEST_ASSERT_TRUE(act.set_clock);
            TEST_ASSERT_EQUAL_INT64(now_s + DKS_CLOCK_MAX_STEP_S, act.new_clock_s);
            TEST_ASSERT_FALSE(act.write_floor);
            now_s = act.new_clock_s;
        } else {
            TEST_ASSERT_FALSE(act.set_clock);
            TEST_ASSERT_FALSE(act.write_floor);
        }
    }

    /* Just before 24 h of uptime: still blocked */
    dks_clock_action_t early = dks_clock_after_welcome(
        &st, now_s, DKS_CLOCK_MIN_INTERVAL_S - 1LL, server_s, leaf_not_after);
    TEST_ASSERT_FALSE(early.set_clock);
    TEST_ASSERT_FALSE(early.write_floor);

    /* At 24 h of uptime: next 7-day step and floor write allowed */
    dks_clock_action_t next = dks_clock_after_welcome(
        &st, now_s, 100LL + DKS_CLOCK_MIN_INTERVAL_S, server_s, leaf_not_after);
    TEST_ASSERT_TRUE(next.set_clock);
    TEST_ASSERT_EQUAL_INT64(now_s + DKS_CLOCK_MAX_STEP_S, next.new_clock_s);
    TEST_ASSERT_TRUE(next.write_floor);
    TEST_ASSERT_EQUAL_INT64(now_s + DKS_CLOCK_MAX_STEP_S, next.new_floor_s);
}

static void test_future_server_time_capped_by_leaf_not_after_minus_1d(void)
{
    int64_t now_s = 1800000000LL;
    int64_t leaf_not_after = now_s + 3LL * 86400LL;
    int64_t cert_cap = leaf_not_after - DKS_CLOCK_CERT_MARGIN_S;
    int64_t far_future = now_s + 365LL * 86400LL;
    dks_clock_state_t st = {
        .saved_floor = 0LL,
    };

    dks_clock_action_t act = dks_clock_after_welcome(&st, now_s, 5LL, far_future, leaf_not_after);
    TEST_ASSERT_TRUE(act.set_clock);
    TEST_ASSERT_EQUAL_INT64(cert_cap, act.new_clock_s);
    TEST_ASSERT_TRUE(act.write_floor);
    TEST_ASSERT_EQUAL_INT64(now_s, act.new_floor_s);
    TEST_ASSERT_TRUE(st.saved_floor <= cert_cap);
}

static void test_floor_never_written_later_than_cert_cap(void)
{
    int64_t now_s = 1800000000LL;
    /* Certificate expires in 12 hours: cert_cap is 12 hours in the past relative to now_s */
    int64_t leaf_not_after = now_s + 43200LL;
    int64_t cert_cap = leaf_not_after - DKS_CLOCK_CERT_MARGIN_S;
    dks_clock_state_t st = {
        .saved_floor = 0LL,
    };

    dks_clock_action_t act = dks_clock_after_welcome(&st, now_s, 10LL, now_s + 1000LL, leaf_not_after);
    TEST_ASSERT_FALSE(act.set_clock);
    TEST_ASSERT_TRUE(act.write_floor);
    TEST_ASSERT_EQUAL_INT64(cert_cap, act.new_floor_s);
    TEST_ASSERT_TRUE(act.new_floor_s <= cert_cap);
}

static void test_past_leaf_not_after_changes_nothing(void)
{
    int64_t now_s = 1800000000LL;
    dks_clock_state_t st = {
        .saved_floor = now_s - 100LL,
    };

    dks_clock_action_t act1 = dks_clock_after_welcome(&st, now_s, 10LL, now_s + 1000LL, now_s);
    TEST_ASSERT_FALSE(act1.set_clock);
    TEST_ASSERT_FALSE(act1.write_floor);

    dks_clock_action_t act2 = dks_clock_after_welcome(&st, now_s, 10LL, now_s + 1000LL, now_s - 1LL);
    TEST_ASSERT_FALSE(act2.set_clock);
    TEST_ASSERT_FALSE(act2.write_floor);

    dks_clock_action_t act3 = dks_clock_after_welcome(&st, now_s, 10LL, now_s + 1000LL, DKS_CLOCK_CERT_MARGIN_S);
    TEST_ASSERT_FALSE(act3.set_clock);
    TEST_ASSERT_FALSE(act3.write_floor);
}

static void test_wipe_saved_floor_writes_new_floor(void)
{
    int64_t now_s = 1800000000LL;
    int64_t leaf_not_after = now_s + 30LL * 86400LL;
    dks_clock_state_t st = {
        .saved_floor = 0LL, /* simulates NVS wipe via reset-settings */
    };

    dks_clock_action_t act = dks_clock_after_welcome(&st, now_s, 15LL, now_s, leaf_not_after);
    TEST_ASSERT_FALSE(act.set_clock);
    TEST_ASSERT_TRUE(act.write_floor);
    TEST_ASSERT_EQUAL_INT64(now_s, act.new_floor_s);
    TEST_ASSERT_EQUAL_INT64(now_s, st.saved_floor);
}

static void test_restart_loop_does_not_ratchet_floor(void)
{
    int64_t build_epoch = 1800000000LL;
    int64_t server_s = build_epoch + 60LL * 86400LL;
    int64_t leaf_not_after = build_epoch + 90LL * 86400LL;
    int64_t nvs_floor = 0LL;

    /* Boot 1: fresh device, no floor in NVS */
    dks_clock_state_t st = {
        .saved_floor = nvs_floor,
        .floor_written = (nvs_floor > 0),
        .last_floor_write_uptime_s = 0,
    };
    int64_t now_s = dks_clock_at_boot(build_epoch, nvs_floor);
    dks_clock_action_t act1 = dks_clock_after_welcome(&st, now_s, 10LL, server_s, leaf_not_after);
    TEST_ASSERT_TRUE(act1.set_clock);
    TEST_ASSERT_TRUE(act1.write_floor);
    TEST_ASSERT_EQUAL_INT64(build_epoch, act1.new_floor_s);
    nvs_floor = act1.new_floor_s;

    /* Rapid reboot loop (10 reboots at 10 s uptime): floor must NOT ratchet */
    for (int r = 0; r < 10; r++) {
        st = (dks_clock_state_t){
            .saved_floor = nvs_floor,
            .floor_written = (nvs_floor > 0),
            .last_floor_write_uptime_s = 0,
        };
        now_s = dks_clock_at_boot(build_epoch, nvs_floor);
        dks_clock_action_t act = dks_clock_after_welcome(&st, now_s, 10LL, server_s, leaf_not_after);
        TEST_ASSERT_TRUE(act.set_clock);
        TEST_ASSERT_FALSE(act.write_floor);
        TEST_ASSERT_EQUAL_INT64(build_epoch, nvs_floor);
    }

    /* After 24 h of real uptime on the current boot: floor may advance */
    now_s = build_epoch + DKS_CLOCK_MAX_STEP_S;
    dks_clock_action_t act_24h = dks_clock_after_welcome(
        &st, now_s, 10LL + DKS_CLOCK_MIN_INTERVAL_S, server_s, leaf_not_after);
    TEST_ASSERT_TRUE(act_24h.set_clock);
    TEST_ASSERT_TRUE(act_24h.write_floor);
    TEST_ASSERT_EQUAL_INT64(now_s + DKS_CLOCK_MAX_STEP_S, act_24h.new_floor_s);
}

static void test_edge_cases_uptime_zero_saved_above_cap_limit_eq_now_int64_max(void)
{
    int64_t now_s = 1800000000LL;
    int64_t leaf_not_after = now_s + 30LL * 86400LL;
    int64_t cert_cap = leaf_not_after - DKS_CLOCK_CERT_MARGIN_S;

    /* uptime_s == 0 with floor_written == true: still blocked for 24 h */
    dks_clock_state_t st_u0 = {
        .saved_floor = now_s,
        .floor_written = true,
        .last_floor_write_uptime_s = 0,
    };
    dks_clock_action_t act_u0 = dks_clock_after_welcome(
        &st_u0, now_s, 0LL, now_s + 1000LL, leaf_not_after);
    TEST_ASSERT_TRUE(act_u0.set_clock);
    TEST_ASSERT_EQUAL_INT64(now_s + 1000LL, act_u0.new_clock_s);
    TEST_ASSERT_FALSE(act_u0.write_floor);

    /* saved_floor > cert_cap: never writes floor backwards */
    dks_clock_state_t st_above = {
        .saved_floor = cert_cap + 1000LL,
        .floor_written = true,
        .last_floor_write_uptime_s = 0,
    };
    dks_clock_action_t act_above = dks_clock_after_welcome(
        &st_above, now_s, DKS_CLOCK_MIN_INTERVAL_S, now_s + 1000LL, leaf_not_after);
    TEST_ASSERT_FALSE(act_above.write_floor);
    TEST_ASSERT_EQUAL_INT64(cert_cap + 1000LL, st_above.saved_floor);

    /* limit == now_s: does not set clock */
    dks_clock_state_t st_eq = {
        .saved_floor = now_s,
        .floor_written = true,
        .last_floor_write_uptime_s = 0,
    };
    dks_clock_action_t act_eq = dks_clock_after_welcome(
        &st_eq, now_s, DKS_CLOCK_MIN_INTERVAL_S, now_s, leaf_not_after);
    TEST_ASSERT_FALSE(act_eq.set_clock);
    TEST_ASSERT_FALSE(act_eq.write_floor);

    /* server_time_s == INT64_MAX: capped cleanly without overflow */
    dks_clock_state_t st_max = {
        .saved_floor = now_s,
        .floor_written = true,
        .last_floor_write_uptime_s = 0,
    };
    dks_clock_action_t act_max = dks_clock_after_welcome(
        &st_max, now_s, DKS_CLOCK_MIN_INTERVAL_S, INT64_MAX, leaf_not_after);
    TEST_ASSERT_TRUE(act_max.set_clock);
    TEST_ASSERT_EQUAL_INT64(now_s + DKS_CLOCK_MAX_STEP_S, act_max.new_clock_s);
    TEST_ASSERT_TRUE(act_max.write_floor);
    TEST_ASSERT_EQUAL_INT64(now_s + DKS_CLOCK_MAX_STEP_S, act_max.new_floor_s);
}

static void test_clock_after_welcome_at_limit(void)
{
    int64_t now_s = 1800000000LL;

    /* Cert cap == now: clock cannot advance and at_limit is reported. */
    dks_clock_state_t st = { .saved_floor = 0LL };
    dks_clock_action_t act = dks_clock_after_welcome(
        &st, now_s, 5LL, now_s + 10LL * 86400LL, now_s + DKS_CLOCK_CERT_MARGIN_S);
    TEST_ASSERT_TRUE(act.at_limit);
    TEST_ASSERT_FALSE(act.set_clock);

    /* Plenty of headroom: not at limit. */
    dks_clock_state_t st2 = { .saved_floor = 0LL };
    dks_clock_action_t far = dks_clock_after_welcome(
        &st2, now_s, 5LL, now_s + 86400LL, now_s + 90LL * 86400LL);
    TEST_ASSERT_FALSE(far.at_limit);
}

void register_clock_floor_tests(void)
{
    RUN_TEST(test_clock_after_welcome_at_limit);
    RUN_TEST(test_boot_max_build_and_floor);
    RUN_TEST(test_utc_to_epoch_known_dates);
    RUN_TEST(test_clock_never_moves_backwards);
    RUN_TEST(test_clock_seven_day_step_cap_and_24h_spacing);
    RUN_TEST(test_future_server_time_capped_by_leaf_not_after_minus_1d);
    RUN_TEST(test_floor_never_written_later_than_cert_cap);
    RUN_TEST(test_past_leaf_not_after_changes_nothing);
    RUN_TEST(test_wipe_saved_floor_writes_new_floor);
    RUN_TEST(test_restart_loop_does_not_ratchet_floor);
    RUN_TEST(test_edge_cases_uptime_zero_saved_above_cap_limit_eq_now_int64_max);
}

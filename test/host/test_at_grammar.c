#include "dks_at_grammar.h"
#include "dks_at_profile.h"
#include "unity.h"

static dks_at_profile_t make_valid_profile(void)
{
    dks_at_profile_t p = {
        .entry_reply = "AT\r\n",
        .already_in_at_reply = "OK\r\n",
        .ok_reply = "OK\r\n",
        .err_reply = "ERR\r\n",
        .exit_reply = "EXIT\r\n",
        .query_names = {"SF", "PWR", "BAUD"},
        .query_count = 3,
        .verified = true,
        .bench_id = "bench-unit-test",
    };
    return p;
}

static void test_at_profile_validation(void)
{
    const dks_at_profile_t *def = dks_at_profile_default();
    TEST_ASSERT_NOT_NULL(def);
    TEST_ASSERT_FALSE(def->verified);
    TEST_ASSERT_FALSE(dks_at_profile_validate(def));

    dks_at_profile_t p = make_valid_profile();
    TEST_ASSERT_TRUE(dks_at_profile_validate(&p));
    TEST_ASSERT_TRUE(dks_at_profile_has_query(&p, "SF"));
    TEST_ASSERT_TRUE(dks_at_profile_has_query(&p, "BAUD"));
    TEST_ASSERT_FALSE(dks_at_profile_has_query(&p, "BW"));

    /* Reject echo or prefix of "+++\r\n" */
    const char *bad_entries[] = {"", "+", "++", "+++", "+++\r", "+++\r\n", "+++\n"};
    for (size_t i = 0; i < sizeof(bad_entries) / sizeof(bad_entries[0]); i++) {
        dks_at_profile_t bad = p;
        bad.entry_reply = bad_entries[i];
        TEST_ASSERT_FALSE(dks_at_profile_validate(&bad));
    }

    dks_at_profile_t no_bench = p;
    no_bench.bench_id = "";
    TEST_ASSERT_FALSE(dks_at_profile_validate(&no_bench));
}

static void test_at_grammar_allowlist_and_refusals(void)
{
    dks_at_profile_t p = make_valid_profile();
    char norm[64];
    uint32_t tmo = 0;

    /* Bare forms */
    TEST_ASSERT_TRUE(dks_at_validate_cmd("at+ver", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_EQUAL_STRING("AT+VER", norm);
    TEST_ASSERT_EQUAL_UINT32(2000U, tmo);

    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+HELP", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_EQUAL_UINT32(2000U, tmo);

    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+SF", &p, norm, sizeof(norm), &tmo));

    /* Query forms */
    TEST_ASSERT_TRUE(dks_at_validate_cmd("at+sf?", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_EQUAL_STRING("AT+SF?", norm);
    TEST_ASSERT_EQUAL_UINT32(1000U, tmo);

    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+BAUD?", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+BW?", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+FOO?", &p, norm, sizeof(norm), &tmo));

    /* Refused commands */
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+EXIT", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("+++", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("ATE", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("ATE0", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+ALLP", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+ALLP=1", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+RESTORE", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+BAUD=19200", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+BAUD=115200", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+UNKNOWN=1", &p, norm, sizeof(norm), &tmo));

    /* Disallowed characters & length > 48 */
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+SF=7\r", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+SF=7\n", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+SF= 7", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(
        dks_at_validate_cmd("AT+NETID=1234567890123456789012345678901234567890", &p, norm, sizeof(norm), &tmo));
}

static void test_at_grammar_set_ranges(void)
{
    dks_at_profile_t p = make_valid_profile();
    char norm[64];
    uint32_t tmo = 0;

    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+SF=7", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+SF=12", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+SF=6", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+SF=13", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+SF=07", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+SF=-7", &p, norm, sizeof(norm), &tmo));

    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+BW=0", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+BW=2", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+BW=3", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+BW=00", &p, norm, sizeof(norm), &tmo));

    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+CR=1", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+CR=4", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+CR=0", &p, norm, sizeof(norm), &tmo));

    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+PWR=10", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+PWR=22", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+PWR=9", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+PWR=23", &p, norm, sizeof(norm), &tmo));

    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+NETID=0", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+NETID=65535", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+NETID=65536", &p, norm, sizeof(norm), &tmo));

    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+LBT=0", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+LBT=1", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+LBT=2", &p, norm, sizeof(norm), &tmo));

    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+MODE=1", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+MODE=0", &p, norm, sizeof(norm), &tmo));

    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+TXCH=80", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+RXCH=0", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+TXCH=81", &p, norm, sizeof(norm), &tmo));

    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+RSSI=0", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+RSSI=1", &p, norm, sizeof(norm), &tmo));

    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+ADDR=65535", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+KEY=0", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_TRUE(dks_at_validate_cmd("AT+COMM=\"8N1\"", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+COMM=8N1", &p, norm, sizeof(norm), &tmo));
    TEST_ASSERT_FALSE(dks_at_validate_cmd("AT+COMM=\"8E1\"", &p, norm, sizeof(norm), &tmo));
}

static void test_at_budget_checker(void)
{
    dks_at_profile_t p = make_valid_profile();
    size_t bad_idx = 99;

    /* 0 commands (radio recover) fits */
    TEST_ASSERT_TRUE(dks_at_check_budget(NULL, 0, &p, &bad_idx));

    /* 6 x AT+VER (6 * 2000 + 6300 = 18300 <= 20000) fits */
    const char *six_ver[6] = {"AT+VER", "AT+VER", "AT+VER", "AT+VER", "AT+VER", "AT+VER"};
    TEST_ASSERT_TRUE(dks_at_check_budget(six_ver, 6, &p, &bad_idx));

    /* 7 x AT+VER (7 * 2000 + 6300 = 20300 > 20000) fails at index 6 */
    const char *seven_ver[7] = {"AT+VER", "AT+VER", "AT+VER", "AT+VER", "AT+VER", "AT+VER", "AT+VER"};
    TEST_ASSERT_FALSE(dks_at_check_budget(seven_ver, 7, &p, &bad_idx));
    TEST_ASSERT_EQUAL_UINT(6, bad_idx);

    /* 8 x 1000ms cmds (8000 + 6300 = 14300 <= 20000) fits */
    const char *eight_std[8] = {"AT+SF=7",    "AT+BW=2",    "AT+CR=1",    "AT+PWR=22",
                                "AT+NETID=1", "AT+TXCH=10", "AT+RXCH=10", "AT+LBT=0"};
    TEST_ASSERT_TRUE(dks_at_check_budget(eight_std, 8, &p, &bad_idx));

    /* 9 commands fails at index 8 */
    const char *nine_std[9] = {"AT+SF=7",    "AT+BW=2",    "AT+CR=1",  "AT+PWR=22", "AT+NETID=1",
                               "AT+TXCH=10", "AT+RXCH=10", "AT+LBT=0", "AT+MODE=1"};
    TEST_ASSERT_FALSE(dks_at_check_budget(nine_std, 9, &p, &bad_idx));
    TEST_ASSERT_EQUAL_UINT(8, bad_idx);
}

void register_at_grammar_tests(void)
{
    RUN_TEST(test_at_profile_validation);
    RUN_TEST(test_at_grammar_allowlist_and_refusals);
    RUN_TEST(test_at_grammar_set_ranges);
    RUN_TEST(test_at_budget_checker);
}

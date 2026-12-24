#include "dks_console_menu.h"
#include "dks_proto_msg.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

static void test_menu_parser_arrows_and_keys(void)
{
    dks_menu_parser_t p;
    dks_menu_parser_init(&p);

    /* ESC [ A -> UP (split across timestamps) */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 0x1BU, 100U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '[', 110U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_UP, dks_menu_parser_feed(&p, 'A', 120U));

    /* ESC [ B -> DOWN */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 0x1BU, 200U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '[', 205U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_DOWN, dks_menu_parser_feed(&p, 'B', 210U));

    /* ESC O A -> UP, ESC O B -> DOWN */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 0x1BU, 300U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 'O', 305U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_UP, dks_menu_parser_feed(&p, 'A', 310U));

    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 0x1BU, 400U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 'O', 405U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_DOWN, dks_menu_parser_feed(&p, 'B', 410U));

    /* Enter (\r standalone and \n standalone; \r\n swallows \n) */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_ENTER, dks_menu_parser_feed(&p, '\r', 500U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, ' ', 505U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_ENTER, dks_menu_parser_feed(&p, '\n', 510U));

    /* Cancel (q, Q, Ctrl-C) */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_CANCEL, dks_menu_parser_feed(&p, 'q', 600U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_CANCEL, dks_menu_parser_feed(&p, 'Q', 610U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_CANCEL, dks_menu_parser_feed(&p, 0x03U, 620U));
}

static void test_menu_parser_lone_esc_timeout(void)
{
    dks_menu_parser_t p;
    dks_menu_parser_init(&p);

    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 0x1BU, 1000U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_tick(&p, 1079U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_CANCEL, dks_menu_parser_tick(&p, 1080U));

    /* Subsequent tick after already cancelled returns NONE */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_tick(&p, 1200U));

    /* Sequence arriving before 80 ms timeout succeeds */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 0x1BU, 2000U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_tick(&p, 2050U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '[', 2060U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_UP, dks_menu_parser_feed(&p, 'A', 2070U));
}

static void test_menu_parser_numeric_fallback_and_backspace(void)
{
    dks_menu_parser_t p;
    dks_menu_parser_init(&p);

    /* Single digit '3' + Enter */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '3', 10U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_SELECT_NUM, dks_menu_parser_feed(&p, '\r', 20U));
    TEST_ASSERT_EQUAL_UINT32(3U, p.selected_num);

    /* Multi-digit '1', '2', backspace (0x08), '4', DEL (0x7F), '5' + \n -> 15 */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '1', 30U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '2', 31U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 0x08U, 32U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '4', 33U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 0x7FU, 34U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '5', 35U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_SELECT_NUM, dks_menu_parser_feed(&p, '\n', 36U));
    TEST_ASSERT_EQUAL_UINT32(15U, p.selected_num);

    /* '0' + Enter rejected (1-based index) */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '0', 40U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '\r', 41U));

    /* CRLF swallow: 99\r\n emits SELECT_NUM(99) on \r and NONE on \n */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '9', 50U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '9', 51U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_SELECT_NUM, dks_menu_parser_feed(&p, '\r', 52U));
    TEST_ASSERT_EQUAL_UINT32(99U, p.selected_num);
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '\n', 53U));

    /* Bare \r\n emits ENTER on \r and NONE on \n */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_ENTER, dks_menu_parser_feed(&p, '\r', 60U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '\n', 61U));
}

static void test_menu_parser_partial_csi_ss3_timeout(void)
{
    dks_menu_parser_t p;
    dks_menu_parser_init(&p);

    /* Partial ESC [ expires back to IDLE after 80 ms without cancelling or swallowing next key */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 0x1BU, 1000U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, '[', 1010U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_tick(&p, 1089U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_tick(&p, 1090U));
    TEST_ASSERT_EQUAL(DKS_MENU_STATE_IDLE, p.state);
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_CANCEL, dks_menu_parser_feed(&p, 'q', 1095U));

    /* Partial ESC O expires back to IDLE after 80 ms */
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 0x1BU, 2000U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_feed(&p, 'O', 2010U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_tick(&p, 2089U));
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_NONE, dks_menu_parser_tick(&p, 2090U));
    TEST_ASSERT_EQUAL(DKS_MENU_STATE_IDLE, p.state);
    TEST_ASSERT_EQUAL(DKS_MENU_KEY_ENTER, dks_menu_parser_feed(&p, '\r', 2095U));
}

static void test_menu_nav_and_render(void)
{
    TEST_ASSERT_EQUAL_UINT(0U, dks_menu_move_up(0U, 0U));
    TEST_ASSERT_EQUAL_UINT(0U, dks_menu_move_down(0U, 0U));
    TEST_ASSERT_EQUAL_UINT(2U, dks_menu_move_up(0U, 3U));
    TEST_ASSERT_EQUAL_UINT(1U, dks_menu_move_up(2U, 3U));
    TEST_ASSERT_EQUAL_UINT(0U, dks_menu_move_down(2U, 3U));
    TEST_ASSERT_EQUAL_UINT(1U, dks_menu_move_down(0U, 3U));

    char out[2048];
    TEST_ASSERT_TRUE(dks_menu_render(NULL, 0U, 0U, 10U, out, sizeof(out)));
    TEST_ASSERT_NOT_NULL(strstr(out, "No gates available."));

    dks_menu_gate_t gates[3] = {
        {.name = "North Entry", .phone = "2145550101", .is_current = false},
        {.name = "South Exit", .phone = "2145550102", .is_current = true},
        {.name = "Service Gate", .phone = "2145550103", .is_current = false},
    };
    TEST_ASSERT_TRUE(dks_menu_render(gates, 3U, 1U, 10U, out, sizeof(out)));
    TEST_ASSERT_NOT_NULL(strstr(out, "  1) North Entry (2145550101)\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(out, "\x1b[7m> 2) South Exit (2145550102) [current]\x1b[0m\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(out, "  3) Service Gate (2145550103)\r\n"));
    TEST_ASSERT_NULL(strstr(out, "above)"));
    TEST_ASSERT_NULL(strstr(out, "below)"));

    /* Bounded scroll window over 25 gates */
    dks_menu_gate_t many[25];
    for (size_t i = 0U; i < 25U; i++) {
        /* cppcheck-suppress legacyUninitvar -- many[i].name is only an snprintf destination and sizeof operand */
        snprintf(many[i].name, sizeof(many[i].name), "Gate %zu", i + 1U);
        snprintf(many[i].phone, sizeof(many[i].phone), "55500%02zu", i + 1U);
        many[i].is_current = (i == 12U);
    }

    char large[4096];
    TEST_ASSERT_TRUE(dks_menu_render(many, 25U, 0U, 10U, large, sizeof(large)));
    TEST_ASSERT_NULL(strstr(large, "above)"));
    TEST_ASSERT_NOT_NULL(strstr(large, "... (15 below)"));

    TEST_ASSERT_TRUE(dks_menu_render(many, 25U, 12U, 10U, large, sizeof(large)));
    TEST_ASSERT_NOT_NULL(strstr(large, "... (7 above)"));
    TEST_ASSERT_NOT_NULL(strstr(large, "\x1b[7m> 13) Gate 13 (5550013) [current]\x1b[0m"));
    TEST_ASSERT_NOT_NULL(strstr(large, "... (8 below)"));

    TEST_ASSERT_TRUE(dks_menu_render(many, 25U, 24U, 10U, large, sizeof(large)));
    TEST_ASSERT_NOT_NULL(strstr(large, "... (15 above)"));
    TEST_ASSERT_NULL(strstr(large, "below)"));

    /* Tiny buffer fails cleanly */
    char tiny[8];
    TEST_ASSERT_FALSE(dks_menu_render(gates, 3U, 0U, 10U, tiny, sizeof(tiny)));
}

static void test_dc24_proto_messages(void)
{
    char buf[256];
    TEST_ASSERT_TRUE(dks_proto_build_console_auth_start(7U, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("{\"type\":\"console_auth_start\",\"id\":7}", buf);
    TEST_ASSERT_FALSE(dks_proto_build_console_auth_start(0U, buf, sizeof(buf)));
    TEST_ASSERT_FALSE(dks_proto_build_console_auth_start(1U, buf, 10U));

    TEST_ASSERT_TRUE(dks_proto_build_console_gate_assign(8U, "2145550102", buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("{\"type\":\"console_gate_assign\",\"id\":8,\"gatePhone\":\"2145550102\"}", buf);
    TEST_ASSERT_FALSE(dks_proto_build_console_gate_assign(8U, "", buf, sizeof(buf)));

    dks_console_auth_challenge_t ch;
    TEST_ASSERT_TRUE(
        dks_proto_parse_console_auth_challenge("{\"type\":\"console_auth_challenge\",\"id\":7,"
                                               "\"code\":\"ABCD-EFGH\",\"url\":\"https://gate.example.com/approve\","
                                               "\"expiresInS\":300}",
                                               &ch));
    TEST_ASSERT_EQUAL_UINT32(7U, ch.id);
    TEST_ASSERT_EQUAL_STRING("ABCD-EFGH", ch.code);
    TEST_ASSERT_EQUAL_STRING("https://gate.example.com/approve", ch.url);
    TEST_ASSERT_EQUAL_UINT32(300U, ch.expires_in_s);

    TEST_ASSERT_FALSE(dks_proto_parse_console_auth_challenge(
        "{\"type\":\"wrong\",\"id\":7,\"code\":\"ABCD-EFGH\",\"url\":\"https://x\",\"expiresInS\":10}", &ch));
    TEST_ASSERT_FALSE(dks_proto_parse_console_auth_challenge(
        "{\"type\":\"console_auth_challenge\",\"id\":0,\"code\":\"ABCD-EFGH\",\"url\":\"https://x\",\"expiresInS\":10}",
        &ch));

    dks_console_auth_result_t res;
    TEST_ASSERT_TRUE(dks_proto_parse_console_auth_result(
        "{\"type\":\"console_auth_result\",\"id\":7,\"status\":\"approved\",\"user\":\"alice\","
        "\"gates\":[{\"name\":\"Main\",\"phone\":\"2145550101\",\"assigned\":true},"
        "{\"name\":\"Rear\",\"phone\":\"2145550102\",\"assigned\":false}]}",
        &res));
    TEST_ASSERT_EQUAL_UINT32(7U, res.id);
    TEST_ASSERT_TRUE(res.ok);
    TEST_ASSERT_EQUAL_STRING("approved", res.status);
    TEST_ASSERT_EQUAL_STRING("alice", res.username);
    TEST_ASSERT_EQUAL_UINT(2U, res.gate_count);
    TEST_ASSERT_EQUAL_UINT(2U, res.total_gates);
    TEST_ASSERT_FALSE(res.gates_truncated);
    TEST_ASSERT_EQUAL_STRING("Main", res.gates[0].name);
    TEST_ASSERT_EQUAL_STRING("2145550101", res.gates[0].phone);
    TEST_ASSERT_TRUE(res.gates[0].is_current);
    TEST_ASSERT_FALSE(res.gates[1].is_current);

    TEST_ASSERT_TRUE(
        dks_proto_parse_console_auth_result("{\"type\":\"console_auth_result\",\"id\":7,\"status\":\"denied\"}", &res));
    TEST_ASSERT_FALSE(res.ok);
    TEST_ASSERT_EQUAL_STRING("denied", res.status);
    TEST_ASSERT_EQUAL_UINT(0U, res.gate_count);

    TEST_ASSERT_TRUE(dks_proto_parse_console_auth_result(
        "{\"type\":\"console_auth_result\",\"id\":7,\"status\":\"expired\",\"error\":\"timed_out\"}", &res));
    TEST_ASSERT_FALSE(res.ok);
    TEST_ASSERT_EQUAL_STRING("expired", res.status);
    TEST_ASSERT_EQUAL_STRING("timed_out", res.error);

    /* Unknown status rejected */
    TEST_ASSERT_FALSE(dks_proto_parse_console_auth_result(
        "{\"type\":\"console_auth_result\",\"id\":7,\"status\":\"pending\"}", &res));

    /* VT100 control-char stripping & over-long display string truncation */
    TEST_ASSERT_TRUE(dks_proto_parse_console_auth_result(
        "{\"type\":\"console_auth_result\",\"id\":9,\"status\":\"approved\","
        "\"user\":\"al\\u001b[31mice\\r\\n\","
        "\"gates\":[{\"name\":\"VeryLongGateName012345678901234567890123456789012345678901234567890123456789\\u001b["
        "2J\","
        "\"phone\":\"2145550101\",\"assigned\":true}]}",
        &res));
    TEST_ASSERT_TRUE(res.ok);
    TEST_ASSERT_EQUAL_STRING("al[31mice", res.username);
    TEST_ASSERT_EQUAL_UINT(64U, strlen(res.gates[0].name));
    TEST_ASSERT_NULL(strchr(res.gates[0].name, '\x1b'));

    /* Strict phone rejection: control char or over-long phone fails */
    TEST_ASSERT_FALSE(dks_proto_parse_console_auth_result(
        "{\"type\":\"console_auth_result\",\"id\":9,\"status\":\"approved\",\"user\":\"alice\","
        "\"gates\":[{\"name\":\"Main\",\"phone\":\"214555\\u001b0101\",\"assigned\":true}]}",
        &res));
    TEST_ASSERT_FALSE(dks_proto_parse_console_auth_result(
        "{\"type\":\"console_auth_result\",\"id\":9,\"status\":\"approved\",\"user\":\"alice\","
        "\"gates\":[{\"name\":\"Main\",\"phone\":\"123456789012345678901234567890123\",\"assigned\":true}]}",
        &res));

    /* > 64 gates truncation */
    {
        char big[8192];
        size_t pos = 0U;
        int n = snprintf(
            big, sizeof(big),
            "{\"type\":\"console_auth_result\",\"id\":10,\"status\":\"approved\",\"user\":\"bob\",\"gates\":[");
        TEST_ASSERT_TRUE(n > 0 && (size_t)n < sizeof(big));
        pos = (size_t)n;
        for (size_t i = 0U; i < 70U; i++) {
            size_t rem = sizeof(big) - pos;
            n = snprintf(big + pos, rem, "%s{\"name\":\"G%zu\",\"phone\":\"555%04zu\",\"assigned\":false}",
                         (i > 0U) ? "," : "", i, i);
            TEST_ASSERT_TRUE(n > 0 && (size_t)n < rem);
            pos += (size_t)n;
        }
        size_t rem = sizeof(big) - pos;
        n = snprintf(big + pos, rem, "]}");
        TEST_ASSERT_TRUE(n > 0 && (size_t)n < rem);
        TEST_ASSERT_TRUE(dks_proto_parse_console_auth_result(big, &res));
        TEST_ASSERT_EQUAL_UINT(64U, res.gate_count);
        TEST_ASSERT_EQUAL_UINT(70U, res.total_gates);
        TEST_ASSERT_TRUE(res.gates_truncated);
    }

    dks_console_gate_assign_result_t gres;
    TEST_ASSERT_TRUE(dks_proto_parse_console_gate_assign_result(
        "{\"type\":\"console_gate_assign_result\",\"id\":8,\"ok\":true}", &gres));
    TEST_ASSERT_EQUAL_UINT32(8U, gres.id);
    TEST_ASSERT_TRUE(gres.ok);
    TEST_ASSERT_EQUAL_STRING("", gres.gate_name);
    TEST_ASSERT_EQUAL_STRING("", gres.gate_phone);

    TEST_ASSERT_TRUE(
        dks_proto_parse_console_gate_assign_result("{\"type\":\"console_gate_assign_result\",\"id\":8,\"ok\":true,"
                                                   "\"gateName\":\"Main\\u001b[0m\",\"gatePhone\":\"2145550101\"}",
                                                   &gres));
    TEST_ASSERT_EQUAL_STRING("Main[0m", gres.gate_name);
    TEST_ASSERT_EQUAL_STRING("2145550101", gres.gate_phone);

    TEST_ASSERT_TRUE(dks_proto_parse_console_gate_assign_result(
        "{\"type\":\"console_gate_assign_result\",\"id\":8,\"ok\":false,\"error\":\"forbidden\"}", &gres));
    TEST_ASSERT_FALSE(gres.ok);
    TEST_ASSERT_EQUAL_STRING("forbidden", gres.error);
}

void register_console_menu_tests(void)
{
    RUN_TEST(test_menu_parser_arrows_and_keys);
    RUN_TEST(test_menu_parser_lone_esc_timeout);
    RUN_TEST(test_menu_parser_numeric_fallback_and_backspace);
    RUN_TEST(test_menu_parser_partial_csi_ss3_timeout);
    RUN_TEST(test_menu_nav_and_render);
    RUN_TEST(test_dc24_proto_messages);
}

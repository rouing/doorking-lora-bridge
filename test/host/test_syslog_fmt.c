#include "dks_syslog_fmt.h"
#include "unity.h"

#include <string.h>

static void test_syslog_format_rfc5424_with_valid_epoch(void)
{
    char out[512];
    /* 1700000000 = 2023-11-14T22:13:20Z */
    size_t n = dks_syslog_format(
        out, sizeof(out),
        DKS_SYSLOG_FACILITY_LOCAL0,
        DKS_SYSLOG_SEV_INFO,
        1700000000LL,
        "dks-bridge-01",
        "dks-bridge",
        "eth_mgr: link up");

    const char *expected = "<134>1 2023-11-14T22:13:20Z dks-bridge-01 dks-bridge - - - eth_mgr: link up";
    TEST_ASSERT_EQUAL_UINT(strlen(expected), n);
    TEST_ASSERT_EQUAL_STRING(expected, out);
}

static void test_syslog_format_leap_day_utc(void)
{
    char out[512];
    /* 1709164800 = 2024-02-29T00:00:00Z (leap year) */
    size_t n = dks_syslog_format(
        out, sizeof(out),
        DKS_SYSLOG_FACILITY_LOCAL0,
        DKS_SYSLOG_SEV_WARNING,
        1709164800LL,
        "bridge",
        "app",
        "leap");

    const char *expected = "<132>1 2024-02-29T00:00:00Z bridge app - - - leap";
    TEST_ASSERT_EQUAL_UINT(strlen(expected), n);
    TEST_ASSERT_EQUAL_STRING(expected, out);
}

static void test_syslog_format_epoch_below_floor_uses_nilvalue(void)
{
    char out[512];
    size_t n = dks_syslog_format(
        out, sizeof(out),
        DKS_SYSLOG_FACILITY_LOCAL0,
        DKS_SYSLOG_SEV_ERR,
        1699999999LL,
        "bridge",
        "dks",
        "booting");

    const char *expected = "<131>1 - bridge dks - - - booting";
    TEST_ASSERT_EQUAL_UINT(strlen(expected), n);
    TEST_ASSERT_EQUAL_STRING(expected, out);

    n = dks_syslog_format(
        out, sizeof(out),
        DKS_SYSLOG_FACILITY_LOCAL0,
        DKS_SYSLOG_SEV_DEBUG,
        -100LL,
        "bridge",
        "dks",
        "negative epoch");
    expected = "<135>1 - bridge dks - - - negative epoch";
    TEST_ASSERT_EQUAL_UINT(strlen(expected), n);
    TEST_ASSERT_EQUAL_STRING(expected, out);
}

static void test_syslog_format_null_and_empty_fields(void)
{
    char out[256];
    size_t n = dks_syslog_format(
        out, sizeof(out),
        DKS_SYSLOG_FACILITY_LOCAL0,
        DKS_SYSLOG_SEV_INFO,
        0LL,
        NULL,
        "",
        NULL);

    const char *expected = "<134>1 - - - - - - ";
    TEST_ASSERT_EQUAL_UINT(strlen(expected), n);
    TEST_ASSERT_EQUAL_STRING(expected, out);
}

static void test_syslog_format_sanitizes_control_chars_and_crlf(void)
{
    char out[512];
    const char *dirty = "line1\r\nline2\tctrl\x01\x1b\x7f" "end\r\n";
    size_t n = dks_syslog_format(
        out, sizeof(out),
        DKS_SYSLOG_FACILITY_LOCAL0,
        DKS_SYSLOG_SEV_INFO,
        1700000000LL,
        "my host\n",
        "my app\t",
        dirty);

    const char *expected = "<134>1 2023-11-14T22:13:20Z my_host_ my_app_ - - - line1 line2 ctrl   end";
    TEST_ASSERT_EQUAL_UINT(strlen(expected), n);
    TEST_ASSERT_EQUAL_STRING(expected, out);

    for (size_t i = 0U; i < n; i++) {
        unsigned char c = (unsigned char)out[i];
        TEST_ASSERT_TRUE(c >= 0x20U && c < 0x7fU);
    }
}

static void test_syslog_format_truncation_and_512_cap(void)
{
    char long_msg[700];
    memset(long_msg, 'A', sizeof(long_msg) - 1U);
    long_msg[sizeof(long_msg) - 1U] = '\0';

    /* Buffer larger than 512 must still cap at 512 bytes (511 chars + NUL) */
    char big_out[1024];
    memset(big_out, 0x5A, sizeof(big_out));
    size_t n = dks_syslog_format(
        big_out, sizeof(big_out),
        DKS_SYSLOG_FACILITY_LOCAL0,
        DKS_SYSLOG_SEV_INFO,
        1700000000LL,
        "host",
        "app",
        long_msg);
    TEST_ASSERT_EQUAL_UINT(511U, n);
    TEST_ASSERT_EQUAL_UINT(511U, strlen(big_out));
    TEST_ASSERT_EQUAL_UINT8('\0', (uint8_t)big_out[511]);
    TEST_ASSERT_EQUAL_UINT8(0x5AU, (uint8_t)big_out[512]);

    /* Small out_cap truncates cleanly and NUL-terminates */
    char small_out[24];
    n = dks_syslog_format(
        small_out, sizeof(small_out),
        DKS_SYSLOG_FACILITY_LOCAL0,
        DKS_SYSLOG_SEV_ERR,
        1700000000LL,
        "host",
        "app",
        long_msg);
    TEST_ASSERT_EQUAL_UINT(23U, n);
    TEST_ASSERT_EQUAL_UINT(23U, strlen(small_out));
    TEST_ASSERT_EQUAL_UINT8('\0', (uint8_t)small_out[23]);

    /* Tiny out_cap = 1 */
    char tiny[2] = {'X', 'Y'};
    n = dks_syslog_format(tiny, 1U, 16U, 6U, 0LL, "h", "a", "m");
    TEST_ASSERT_EQUAL_UINT(0U, n);
    TEST_ASSERT_EQUAL_UINT8('\0', (uint8_t)tiny[0]);
    TEST_ASSERT_EQUAL_UINT8('Y', (uint8_t)tiny[1]);

    /* NULL / 0 cap */
    TEST_ASSERT_EQUAL_UINT(0U, dks_syslog_format(NULL, 64U, 16U, 6U, 0LL, "h", "a", "m"));
    TEST_ASSERT_EQUAL_UINT(0U, dks_syslog_format(tiny, 0U, 16U, 6U, 0LL, "h", "a", "m"));
}

static void test_syslog_esp_level_mapping(void)
{
    TEST_ASSERT_EQUAL_UINT8(3U, dks_syslog_severity_from_esp_char('E'));
    TEST_ASSERT_EQUAL_UINT8(4U, dks_syslog_severity_from_esp_char('W'));
    TEST_ASSERT_EQUAL_UINT8(6U, dks_syslog_severity_from_esp_char('I'));
    TEST_ASSERT_EQUAL_UINT8(7U, dks_syslog_severity_from_esp_char('D'));
    TEST_ASSERT_EQUAL_UINT8(7U, dks_syslog_severity_from_esp_char('V'));
    TEST_ASSERT_EQUAL_UINT8(6U, dks_syslog_severity_from_esp_char('?'));

    TEST_ASSERT_EQUAL_UINT8(3U, dks_syslog_severity_from_esp_line("E (1234) tag: boom"));
    TEST_ASSERT_EQUAL_UINT8(4U, dks_syslog_severity_from_esp_line("\x1b[0;33mW (1234) tag: warn\x1b[0m\n"));
    TEST_ASSERT_EQUAL_UINT8(6U, dks_syslog_severity_from_esp_line("I (99) main: started"));
    TEST_ASSERT_EQUAL_UINT8(7U, dks_syslog_severity_from_esp_line("D (99) ws: frame"));
    TEST_ASSERT_EQUAL_UINT8(7U, dks_syslog_severity_from_esp_line("V (99) at: rx"));
    TEST_ASSERT_EQUAL_UINT8(6U, dks_syslog_severity_from_esp_line("plain message"));
    TEST_ASSERT_EQUAL_UINT8(6U, dks_syslog_severity_from_esp_line(NULL));
}

void register_syslog_fmt_tests(void)
{
    RUN_TEST(test_syslog_format_rfc5424_with_valid_epoch);
    RUN_TEST(test_syslog_format_leap_day_utc);
    RUN_TEST(test_syslog_format_epoch_below_floor_uses_nilvalue);
    RUN_TEST(test_syslog_format_null_and_empty_fields);
    RUN_TEST(test_syslog_format_sanitizes_control_chars_and_crlf);
    RUN_TEST(test_syslog_format_truncation_and_512_cap);
    RUN_TEST(test_syslog_esp_level_mapping);
}

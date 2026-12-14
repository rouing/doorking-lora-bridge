#include "dks_log_page.h"
#include "unity.h"

#include <string.h>

static void test_log_page_oldest_and_incremental(void)
{
    uint8_t buf[32];
    dks_log_ring_t r;
    dks_log_ring_init(&r, buf, sizeof(buf));

    const char *msg1 = "hello ";
    const char *msg2 = "world!";
    dks_log_ring_append(&r, (const uint8_t *)msg1, strlen(msg1));
    dks_log_ring_append(&r, (const uint8_t *)msg2, strlen(msg2));

    char out[16];
    uint32_t next = 0;
    bool lost = true;

    /* since=0 reads from oldest */
    size_t n = dks_log_ring_read_since(&r, 0U, out, 5U, &next, &lost);
    TEST_ASSERT_EQUAL_UINT(5U, n);
    TEST_ASSERT_EQUAL_STRING("hello", out);
    TEST_ASSERT_EQUAL_UINT32(5U, next);
    TEST_ASSERT_FALSE(lost);

    /* incremental page */
    n = dks_log_ring_read_since(&r, next, out, 15U, &next, &lost);
    TEST_ASSERT_EQUAL_UINT(7U, n);
    TEST_ASSERT_EQUAL_STRING(" world!", out);
    TEST_ASSERT_EQUAL_UINT32(12U, next);
    TEST_ASSERT_FALSE(lost);

    /* caught up -> 0 bytes, lost=false */
    n = dks_log_ring_read_since(&r, next, out, 15U, &next, &lost);
    TEST_ASSERT_EQUAL_UINT(0U, n);
    TEST_ASSERT_EQUAL_UINT32(12U, next);
    TEST_ASSERT_FALSE(lost);
}

static void test_log_page_overwritten_sets_lost(void)
{
    uint8_t buf[10];
    dks_log_ring_t r;
    dks_log_ring_init(&r, buf, sizeof(buf));

    dks_log_ring_append(&r, (const uint8_t *)"0123456789", 10U);
    dks_log_ring_append(&r, (const uint8_t *)"ABCDEF", 6U);

    char out[32];
    uint32_t next = 0;
    bool lost = false;

    /* seq 2 was overwritten (oldest is seq 6) */
    size_t n = dks_log_ring_read_since(&r, 2U, out, 31U, &next, &lost);
    TEST_ASSERT_TRUE(lost);
    TEST_ASSERT_EQUAL_UINT(10U, n);
    TEST_ASSERT_EQUAL_STRING("6789ABCDEF", out);
    TEST_ASSERT_EQUAL_UINT32(16U, next);
}

static void test_log_page_uint32_wrap(void)
{
    /* Use non-power-of-2 capacity to also verify head tracking across 2^32 wrap */
    uint8_t buf[30];
    dks_log_ring_t r;
    dks_log_ring_init(&r, buf, sizeof(buf));
    r.write_seq = 0xFFFFFFF0U;

    const char *p1 = "0123456789ABCDEF"; /* 16 bytes -> write_seq = 0x00000000 */
    const char *p2 = "ghijklmnopqrstuvwxyz0123456789AB"; /* 32 bytes -> write_seq = 0x00000020 */
    dks_log_ring_append(&r, (const uint8_t *)p1, 16U);
    TEST_ASSERT_EQUAL_UINT32(0x00000000U, r.write_seq);
    dks_log_ring_append(&r, (const uint8_t *)p2, 32U);
    TEST_ASSERT_EQUAL_UINT32(0x00000020U, r.write_seq);

    /* Oldest in 30-byte ring is at write_seq - 30 = 0x00000002 */
    char out[64];
    uint32_t next = 0;
    bool lost = true;

    /* Valid since before wrap? 0xFFFFFFF5 is older than 0x00000002 -> lost=true */
    size_t n = dks_log_ring_read_since(&r, 0xFFFFFFF5U, out, 63U, &next, &lost);
    TEST_ASSERT_TRUE(lost);
    TEST_ASSERT_EQUAL_UINT(30U, n);
    TEST_ASSERT_EQUAL_STRING("ijklmnopqrstuvwxyz0123456789AB", out);
    TEST_ASSERT_EQUAL_UINT32(0x00000020U, next);

    /* Now test reading across the exact wrap boundary without losing data */
    dks_log_ring_init(&r, buf, sizeof(buf));
    r.write_seq = 0xFFFFFFF8U;
    dks_log_ring_append(&r, (const uint8_t *)"WRAP1234", 8U); /* -> 0x00000000 */
    dks_log_ring_append(&r, (const uint8_t *)"AFTER567", 8U); /* -> 0x00000008 */

    n = dks_log_ring_read_since(&r, 0xFFFFFFF8U, out, 63U, &next, &lost);
    TEST_ASSERT_FALSE(lost);
    TEST_ASSERT_EQUAL_UINT(16U, n);
    TEST_ASSERT_EQUAL_STRING("WRAP1234AFTER567", out);
    TEST_ASSERT_EQUAL_UINT32(0x00000008U, next);
}

static void test_log_page_invalid_utf8_replaced(void)
{
    uint8_t buf[64];
    dks_log_ring_t r;
    dks_log_ring_init(&r, buf, sizeof(buf));

    /* Valid "ok ", valid 2-byte UTF-8 C3 A9 ('é'), invalid 0x80, invalid surrogate ED A0 80, NUL 0x00, " end" */
    const uint8_t raw[] = {
        'o', 'k', ' ',
        0xC3, 0xA9,
        0x80,
        0xED, 0xA0, 0x80,
        0x00,
        ' ', 'e', 'n', 'd'
    };
    dks_log_ring_append(&r, raw, sizeof(raw));

    char out[64];
    uint32_t next = 0;
    bool lost = false;
    size_t n = dks_log_ring_read_since(&r, 0U, out, 63U, &next, &lost);
    TEST_ASSERT_FALSE(lost);
    TEST_ASSERT_EQUAL_UINT(sizeof(raw), n);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)sizeof(raw), next);
    TEST_ASSERT_EQUAL_STRING("ok \xC3\xA9????? end", out);
}

static void test_log_page_secret_hygiene(void)
{
    uint8_t buf[128];
    dks_log_ring_t r;
    dks_log_ring_init(&r, buf, sizeof(buf));

    const char *secret_wifi_pass = "SuperSecretWifiPass99";
    const char *secret_claim_code = "CLAIM-XYZ-987654";
    const char *safe_line = "eth_mgr: link up, dhcp 192.0.2.10\n";
    dks_log_ring_append(&r, (const uint8_t *)safe_line, strlen(safe_line));

    char out[129];
    uint32_t next = 0;
    bool lost = false;
    size_t n = dks_log_ring_read_since(&r, 0U, out, 128U, &next, &lost);
    TEST_ASSERT_EQUAL_UINT(strlen(safe_line), n);
    TEST_ASSERT_NULL(strstr(out, secret_wifi_pass));
    TEST_ASSERT_NULL(strstr(out, secret_claim_code));
}

static void test_log_page_max_1_on_3byte_utf8_makes_progress(void)
{
    uint8_t buf[16];
    dks_log_ring_t r;
    dks_log_ring_init(&r, buf, sizeof(buf));

    /* 3-byte UTF-8 character '€' (E2 82 AC) */
    const uint8_t euro[] = {0xE2, 0x82, 0xAC};
    dks_log_ring_append(&r, euro, sizeof(euro));

    char out[4];
    uint32_t next = 0U;
    bool lost = true;

    for (uint32_t i = 0U; i < 3U; i++) {
        size_t n = dks_log_ring_read_since(&r, next, out, 1U, &next, &lost);
        TEST_ASSERT_FALSE(lost);
        TEST_ASSERT_EQUAL_UINT(1U, n);
        TEST_ASSERT_EQUAL_STRING("?", out);
        TEST_ASSERT_EQUAL_UINT32(i + 1U, next);
    }

    size_t n = dks_log_ring_read_since(&r, next, out, 1U, &next, &lost);
    TEST_ASSERT_EQUAL_UINT(0U, n);
    TEST_ASSERT_EQUAL_UINT32(3U, next);
}

void register_log_page_tests(void)
{
    RUN_TEST(test_log_page_oldest_and_incremental);
    RUN_TEST(test_log_page_overwritten_sets_lost);
    RUN_TEST(test_log_page_uint32_wrap);
    RUN_TEST(test_log_page_invalid_utf8_replaced);
    RUN_TEST(test_log_page_secret_hygiene);
    RUN_TEST(test_log_page_max_1_on_3byte_utf8_makes_progress);
}

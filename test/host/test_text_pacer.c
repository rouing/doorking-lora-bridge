#include "dks_text_pacer.h"
#include "unity.h"

#include <stdlib.h>
#include <string.h>

static void test_text_pacer_priority_and_credit_coalesce(void)
{
    dks_text_pacer_t *p = (dks_text_pacer_t *)malloc(sizeof(dks_text_pacer_t));
    TEST_ASSERT_NOT_NULL(p);

    int64_t t = 1000000LL;
    dks_text_pacer_init(p, t);

    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_4_TELEMETRY, "status", 6));
    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_3_ADMIN_RESULT, "admin", 5));
    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_2_CREDIT, "cred1", 5));
    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_2_CREDIT, "cred2", 5));
    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_1_AUTH_HELLO_ACK, "hello", 5));

    char buf[64];
    size_t len = 0;
    int64_t next_us = 0;

    TEST_ASSERT_TRUE(dks_text_pacer_dequeue(p, t, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_STRING("hello", buf);

    TEST_ASSERT_TRUE(dks_text_pacer_dequeue(p, t, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_STRING("cred2", buf);

    TEST_ASSERT_TRUE(dks_text_pacer_dequeue(p, t, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_STRING("admin", buf);

    TEST_ASSERT_TRUE(dks_text_pacer_dequeue(p, t, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_STRING("status", buf);

    TEST_ASSERT_FALSE(dks_text_pacer_dequeue(p, t, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_INT64(INT64_MAX, next_us);

    free(p);
}

static void test_text_pacer_burst_16_and_8_per_s(void)
{
    dks_text_pacer_t *p = (dks_text_pacer_t *)malloc(sizeof(dks_text_pacer_t));
    TEST_ASSERT_NOT_NULL(p);

    int64_t t = 5000000LL;
    dks_text_pacer_init(p, t);

    char buf[64];
    size_t len = 0;
    int64_t next_us = 0;

    for (int i = 0; i < 16; i++) {
        TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_4_TELEMETRY, "msg", 3));
        TEST_ASSERT_TRUE(dks_text_pacer_dequeue(p, t, buf, sizeof(buf), &len, &next_us));
    }

    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_4_TELEMETRY, "msg17", 5));
    TEST_ASSERT_FALSE(dks_text_pacer_dequeue(p, t, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_INT64(t + DKS_TEXT_PACER_REFILL_US, next_us);

    TEST_ASSERT_TRUE(dks_text_pacer_dequeue(p, t + DKS_TEXT_PACER_REFILL_US, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_STRING("msg17", buf);

    free(p);
}

static void test_text_pacer_drop_credit_and_final_credit_order(void)
{
    dks_text_pacer_t *p = (dks_text_pacer_t *)malloc(sizeof(dks_text_pacer_t));
    TEST_ASSERT_NOT_NULL(p);

    int64_t t = 2000000LL;
    dks_text_pacer_init(p, t);

    /* Queue stale Tier 2 credit plus Tier 3/4 messages, then drop Tier 2 */
    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_4_TELEMETRY, "status", 6));
    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_3_ADMIN_RESULT, "admin", 5));
    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_2_CREDIT, "stale_cred", 10));
    dks_text_pacer_drop_credit(p);
    TEST_ASSERT_EQUAL_UINT(2U, dks_text_pacer_pending_count(p));

    /* Enqueue final credit at Tier 1 right before session_ack closed */
    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_1_AUTH_HELLO_ACK, "final_cred", 10));
    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_1_AUTH_HELLO_ACK, "ack_closed", 10));

    char buf[64];
    size_t len = 0;
    int64_t next_us = 0;

    TEST_ASSERT_TRUE(dks_text_pacer_dequeue(p, t, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_STRING("final_cred", buf);
    TEST_ASSERT_TRUE(dks_text_pacer_dequeue(p, t, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_STRING("ack_closed", buf);
    TEST_ASSERT_TRUE(dks_text_pacer_dequeue(p, t, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_STRING("admin", buf);
    TEST_ASSERT_TRUE(dks_text_pacer_dequeue(p, t, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_STRING("status", buf);
    TEST_ASSERT_FALSE(dks_text_pacer_dequeue(p, t, buf, sizeof(buf), &len, &next_us));

    free(p);
}

static void test_text_pacer_gated_holds_prio2_to_4_before_welcome(void)
{
    dks_text_pacer_t *p = (dks_text_pacer_t *)malloc(sizeof(dks_text_pacer_t));
    TEST_ASSERT_NOT_NULL(p);

    int64_t t = 3000000LL;
    dks_text_pacer_init(p, t);

    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_4_TELEMETRY, "status", 6));
    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_2_CREDIT, "cred", 4));
    TEST_ASSERT_TRUE(dks_text_pacer_enqueue(p, DKS_TEXT_PRIO_1_AUTH_HELLO_ACK, "auth", 4));

    char buf[64];
    size_t len = 0;
    int64_t next_us = 0;

    /* Before welcome: Tier 1 (auth) is sent, Tier 2-4 are held */
    TEST_ASSERT_TRUE(dks_text_pacer_dequeue_gated(p, t, false, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_STRING("auth", buf);
    TEST_ASSERT_EQUAL_INT64(INT64_MAX, next_us);

    TEST_ASSERT_FALSE(dks_text_pacer_dequeue_gated(p, t, false, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_INT64(INT64_MAX, next_us);

    /* After welcome: Tier 2-4 drain in priority order */
    TEST_ASSERT_TRUE(dks_text_pacer_dequeue_gated(p, t, true, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_STRING("cred", buf);
    TEST_ASSERT_TRUE(dks_text_pacer_dequeue_gated(p, t, true, buf, sizeof(buf), &len, &next_us));
    TEST_ASSERT_EQUAL_STRING("status", buf);

    free(p);
}

void register_text_pacer_tests(void)
{
    RUN_TEST(test_text_pacer_priority_and_credit_coalesce);
    RUN_TEST(test_text_pacer_burst_16_and_8_per_s);
    RUN_TEST(test_text_pacer_drop_credit_and_final_credit_order);
    RUN_TEST(test_text_pacer_gated_holds_prio2_to_4_before_welcome);
}

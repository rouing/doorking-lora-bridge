#include "dks_radio_state.h"
#include "unity.h"
#include <string.h>

static void test_radio_state_clear_and_encode_decode(void)
{
    dks_radio_rtc_record_t rec;
    dks_radio_state_t state = DKS_RADIO_UNKNOWN;
    bool um = true;

    dks_radio_rtc_clear(&rec);
    TEST_ASSERT_EQUAL_HEX32(DKS_RADIO_RTC_MAGIC, rec.magic);
    TEST_ASSERT_TRUE(dks_radio_rtc_decode(&rec, false, &state, &um));
    TEST_ASSERT_EQUAL(DKS_RADIO_OK, state);
    TEST_ASSERT_FALSE(um);

    dks_radio_rtc_encode(&rec, DKS_RADIO_UNKNOWN, false, true);
    TEST_ASSERT_TRUE(dks_radio_rtc_decode(&rec, false, &state, &um));
    TEST_ASSERT_EQUAL(DKS_RADIO_UNKNOWN, state);
    TEST_ASSERT_TRUE(um);
}

static void test_radio_state_power_on_resets_clean(void)
{
    dks_radio_rtc_record_t rec;
    memset(&rec, 0xA5, sizeof(rec)); /* Garbage / corrupt */

    dks_radio_state_t state = DKS_RADIO_UNKNOWN;
    bool um = true;
    TEST_ASSERT_TRUE(dks_radio_rtc_decode(&rec, true, &state, &um));
    TEST_ASSERT_EQUAL(DKS_RADIO_OK, state);
    TEST_ASSERT_FALSE(um);
}

static void test_radio_state_bad_crc_and_rct_in_progress(void)
{
    dks_radio_rtc_record_t rec;
    dks_radio_state_t state = DKS_RADIO_OK;
    bool um = false;

    /* Bad CRC on non-power-on reset -> UNKNOWN */
    dks_radio_rtc_clear(&rec);
    rec.crc32 ^= 0x01U;
    TEST_ASSERT_FALSE(dks_radio_rtc_decode(&rec, false, &state, &um));
    TEST_ASSERT_EQUAL(DKS_RADIO_UNKNOWN, state);
    TEST_ASSERT_FALSE(um);

    /* Bad magic on non-power-on reset -> UNKNOWN */
    dks_radio_rtc_clear(&rec);
    rec.magic = 0x12345678U;
    TEST_ASSERT_FALSE(dks_radio_rtc_decode(&rec, false, &state, &um));
    TEST_ASSERT_EQUAL(DKS_RADIO_UNKNOWN, state);

    /* rct_in_progress == true -> UNKNOWN */
    dks_radio_rtc_encode(&rec, DKS_RADIO_OK, true, false);
    TEST_ASSERT_FALSE(dks_radio_rtc_decode(&rec, false, &state, &um));
    TEST_ASSERT_EQUAL(DKS_RADIO_UNKNOWN, state);
}

static void test_radio_state_strings(void)
{
    TEST_ASSERT_EQUAL_STRING("ok", dks_radio_state_str(DKS_RADIO_OK));
    TEST_ASSERT_EQUAL_STRING("busy", dks_radio_state_str(DKS_RADIO_BUSY));
    TEST_ASSERT_EQUAL_STRING("unknown", dks_radio_state_str(DKS_RADIO_UNKNOWN));
}

void register_radio_state_tests(void)
{
    RUN_TEST(test_radio_state_clear_and_encode_decode);
    RUN_TEST(test_radio_state_power_on_resets_clean);
    RUN_TEST(test_radio_state_bad_crc_and_rct_in_progress);
    RUN_TEST(test_radio_state_strings);
}

#include <string.h>
#include "dks_e220.h"
#include "unity.h"

static void test_e220_decode_encode_roundtrip(void)
{
    const uint8_t rep[14] = {0xC1, 0x00, 0x0B, 0x12, 0x34, 0x85, 0xE1, 0x17, 0xDB, 0xAB, 0xCD, 0x32, 0x0A, 0x16};
    dks_e220_cfg_t c;
    TEST_ASSERT_TRUE(dks_e220_decode_read_reply(rep, &c));
    TEST_ASSERT_EQUAL_HEX16(0x1234, c.address);
    TEST_ASSERT_EQUAL_UINT8(4, c.baud_idx);
    TEST_ASSERT_EQUAL_UINT8(0, c.parity_idx);
    TEST_ASSERT_EQUAL_UINT8(5, c.air_rate_idx);
    TEST_ASSERT_EQUAL_UINT8(3, c.packet_size_idx);
    TEST_ASSERT_TRUE(c.channel_rssi);
    TEST_ASSERT_EQUAL_UINT8(1, c.power_idx);
    TEST_ASSERT_EQUAL_UINT8(0x17, c.channel);
    TEST_ASSERT_TRUE(c.rssi_byte);
    TEST_ASSERT_TRUE(c.fixed_mode);
    TEST_ASSERT_TRUE(c.lbt);
    TEST_ASSERT_TRUE(c.wor_tx);
    TEST_ASSERT_EQUAL_UINT8(3, c.wor_cycle_idx);
    TEST_ASSERT_EQUAL_HEX16(0xABCD, c.key);
    TEST_ASSERT_EQUAL_UINT8(3, c.ver_major);
    TEST_ASSERT_EQUAL_UINT8(2, c.ver_minor);
    TEST_ASSERT_EQUAL_UINT8(10, c.band_code);
    TEST_ASSERT_EQUAL_UINT8(22, c.cap_dbm);

    uint8_t w[11];
    dks_e220_encode_write_req(&c, w);
    const uint8_t hdr[3] = {0xC0, 0x00, 0x08};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(hdr, w, 3);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(&rep[3], &w[3], 8);
}

static void test_e220_factory_reset_vector(void)
{
    dks_e220_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.baud_idx = 3;
    c.air_rate_idx = 2;
    c.channel = 18;
    c.wor_cycle_idx = 3;
    uint8_t w[11];
    dks_e220_encode_write_req(&c, w);
    const uint8_t exp[11] = {0xC0, 0x00, 0x08, 0x00, 0x00, 0x62, 0x00, 0x12, 0x03, 0x00, 0x00};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(exp, w, 11);
}

static void test_e220_doorking_preset(void)
{
    dks_e220_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.baud_idx = 7;
    c.parity_idx = 2;
    c.air_rate_idx = 1;
    c.packet_size_idx = 3;
    c.power_idx = 3;
    c.rssi_byte = true;
    c.fixed_mode = true;
    c.channel_rssi = true;
    c.channel = 9;
    dks_e220_apply_doorking_preset(&c);
    uint8_t w[11];
    dks_e220_encode_write_req(&c, w);
    TEST_ASSERT_EQUAL_HEX8(0x85, w[5]);
    TEST_ASSERT_EQUAL_HEX8(0x00, w[6]);
    TEST_ASSERT_EQUAL_HEX8(0x00, w[8] & 0xC0);
    TEST_ASSERT_EQUAL_UINT8(9, w[7]);
}

static void test_e220_encode_clamps(void)
{
    dks_e220_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.baud_idx = 200;
    c.parity_idx = 9;
    c.air_rate_idx = 99;
    c.packet_size_idx = 8;
    c.power_idx = 5;
    c.wor_cycle_idx = 12;
    uint8_t w[11];
    dks_e220_encode_write_req(&c, w);
    TEST_ASSERT_EQUAL_HEX8(0xFF, w[5]);
    TEST_ASSERT_EQUAL_HEX8(0xC3, w[6]);
    TEST_ASSERT_EQUAL_HEX8(0x07, w[8]);
}

static void test_e220_freq(void)
{
    TEST_ASSERT_EQUAL_UINT32(410125U + 23000U, dks_e220_freq_khz(10, "E220-400T22S", 23));
    TEST_ASSERT_EQUAL_UINT32(220125U + 40U * 250U, dks_e220_freq_khz(10, "E220-230T22S", 40));
    TEST_ASSERT_EQUAL_UINT32(850125U + 18000U, dks_e220_freq_khz(11, "E220-900T30S", 18));
    TEST_ASSERT_EQUAL_UINT32(850125U + 18000U, dks_e220_freq_khz(11, NULL, 18));
    TEST_ASSERT_EQUAL_UINT32(410125U, dks_e220_freq_khz(10, "", 0));
}

static void test_e220_bad_header(void)
{
    uint8_t rep[14] = {0xC1, 0x00, 0x0B};
    dks_e220_cfg_t c;
    TEST_ASSERT_TRUE(dks_e220_decode_read_reply(rep, &c));
    rep[0] = 0xC0;
    TEST_ASSERT_FALSE(dks_e220_decode_read_reply(rep, &c));
    rep[0] = 0xC1;
    rep[2] = 0x08;
    TEST_ASSERT_FALSE(dks_e220_decode_read_reply(rep, &c));

    const uint8_t okw[11] = {0xC1, 0x00, 0x08};
    const uint8_t badw[11] = {0xC1, 0x00, 0x0B};
    TEST_ASSERT_TRUE(dks_e220_validate_write_reply(okw));
    TEST_ASSERT_FALSE(dks_e220_validate_write_reply(badw));
}

void register_e220_tests(void)
{
    RUN_TEST(test_e220_decode_encode_roundtrip);
    RUN_TEST(test_e220_factory_reset_vector);
    RUN_TEST(test_e220_doorking_preset);
    RUN_TEST(test_e220_encode_clamps);
    RUN_TEST(test_e220_freq);
    RUN_TEST(test_e220_bad_header);
}

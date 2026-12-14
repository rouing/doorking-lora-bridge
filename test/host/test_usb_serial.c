#include "dks_usb_serial.h"
#include "unity.h"

static void test_usb_allowlist_match(void)
{
    static const dks_usb_allow_entry_t entries[] = {
        { 0x1A86U, 0x55D3U, DKS_USB_DRV_CDC_ACM, "CH343" },
        { 0x10C4U, 0xEA60U, DKS_USB_DRV_CP210X,  "CP210x" },
    };

    const dks_usb_allow_entry_t *hit = dks_usb_allowlist_match(entries, 2, 0x1A86U, 0x55D3U);
    TEST_ASSERT_NOT_NULL(hit);
    TEST_ASSERT_EQUAL_INT(DKS_USB_DRV_CDC_ACM, hit->drv);
    TEST_ASSERT_EQUAL_STRING("CH343", hit->name);

    hit = dks_usb_allowlist_match(entries, 2, 0x10C4U, 0xEA60U);
    TEST_ASSERT_NOT_NULL(hit);
    TEST_ASSERT_EQUAL_INT(DKS_USB_DRV_CP210X, hit->drv);
    TEST_ASSERT_EQUAL_STRING("CP210x", hit->name);

    TEST_ASSERT_NULL(dks_usb_allowlist_match(entries, 2, 0x10C4U, 0xEA70U));
    TEST_ASSERT_NULL(dks_usb_allowlist_match(entries, 2, 0x0403U, 0x6001U));
    TEST_ASSERT_NULL(dks_usb_allowlist_match(NULL, 2, 0x1A86U, 0x55D3U));
    TEST_ASSERT_NULL(dks_usb_allowlist_match(entries, 0, 0x1A86U, 0x55D3U));
}

static void test_cp210x_encode_line_ctl(void)
{
    TEST_ASSERT_EQUAL_HEX16(0x0800U, dks_cp210x_encode_line_ctl(8, 0, 0));
    TEST_ASSERT_EQUAL_HEX16(0x0722U, dks_cp210x_encode_line_ctl(7, 2, 2));
}

static void test_cp210x_encode_baud_le(void)
{
    uint8_t out[4] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU };
    dks_cp210x_encode_baud_le(19200U, out);
    TEST_ASSERT_EQUAL_HEX8(0x00U, out[0]);
    TEST_ASSERT_EQUAL_HEX8(0x4BU, out[1]);
    TEST_ASSERT_EQUAL_HEX8(0x00U, out[2]);
    TEST_ASSERT_EQUAL_HEX8(0x00U, out[3]);

    /* NULL pointer safety */
    dks_cp210x_encode_baud_le(19200U, NULL);
}

static void test_cp210x_encode_mhs(void)
{
    TEST_ASSERT_EQUAL_HEX16(0x0303U, dks_cp210x_encode_mhs(true, true));
    TEST_ASSERT_EQUAL_HEX16(0x0300U, dks_cp210x_encode_mhs(false, false));
    TEST_ASSERT_EQUAL_HEX16(0x0301U, dks_cp210x_encode_mhs(true, false));
    TEST_ASSERT_EQUAL_HEX16(0x0302U, dks_cp210x_encode_mhs(false, true));
}

void register_usb_serial_tests(void)
{
    RUN_TEST(test_usb_allowlist_match);
    RUN_TEST(test_cp210x_encode_line_ctl);
    RUN_TEST(test_cp210x_encode_baud_le);
    RUN_TEST(test_cp210x_encode_mhs);
}

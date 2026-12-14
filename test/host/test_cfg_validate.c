#include "dks_cfg_validate.h"
#include "unity.h"

static void test_ipv4_strict_parser(void)
{
    uint8_t ip[4] = {0};

    TEST_ASSERT_TRUE(dks_ipv4_parse("0.0.0.0", ip));
    TEST_ASSERT_EQUAL_UINT8(0, ip[0]);
    TEST_ASSERT_EQUAL_UINT8(0, ip[3]);

    TEST_ASSERT_TRUE(dks_ipv4_parse("192.0.2.10", ip));
    TEST_ASSERT_EQUAL_UINT8(192, ip[0]);
    TEST_ASSERT_EQUAL_UINT8(0, ip[1]);
    TEST_ASSERT_EQUAL_UINT8(2, ip[2]);
    TEST_ASSERT_EQUAL_UINT8(10, ip[3]);

    TEST_ASSERT_TRUE(dks_ipv4_parse("255.255.255.255", ip));
    TEST_ASSERT_EQUAL_UINT8(255, ip[0]);
    TEST_ASSERT_EQUAL_UINT8(255, ip[3]);

    /* Lenient lwIP forms that strict parser must reject (D-46) */
    TEST_ASSERT_FALSE(dks_ipv4_parse(NULL, NULL));
    TEST_ASSERT_FALSE(dks_ipv4_parse("", NULL));
    TEST_ASSERT_FALSE(dks_ipv4_parse("01.2.3.4", NULL));
    TEST_ASSERT_FALSE(dks_ipv4_parse("192.00.2.1", NULL));
    TEST_ASSERT_FALSE(dks_ipv4_parse("0x7f.0.0.1", NULL));
    TEST_ASSERT_FALSE(dks_ipv4_parse("192.0.2", NULL));
    TEST_ASSERT_FALSE(dks_ipv4_parse("192.0.2.1.1", NULL));
    TEST_ASSERT_FALSE(dks_ipv4_parse("256.0.0.1", NULL));
    TEST_ASSERT_FALSE(dks_ipv4_parse("192.0.2.1 ", NULL));
    TEST_ASSERT_FALSE(dks_ipv4_parse(" 192.0.2.1", NULL));
    TEST_ASSERT_FALSE(dks_ipv4_parse("192.0.2.1.", NULL));
    TEST_ASSERT_FALSE(dks_ipv4_parse("192.0.2.-1", NULL));
}

static dks_cfg_fields_t valid_dhcp_cfg(void)
{
    dks_cfg_fields_t cfg = {
        .hostname = "dks-lora-bridge",
        .eth_use_static = false,
        .eth_ip = "",
        .eth_netmask = "255.255.255.0",
        .eth_gateway = "",
        .eth_dns = "",
        .server_url = "wss://bridge.example.com/api/bridge/v1",
        .baud_rate = 19200,
        .data_bits = 8,
        .parity = 0,
        .stop_bits = 0,
    };
    return cfg;
}

static void test_cfg_validate_valid_and_invalid(void)
{
    dks_cfg_fields_t cfg = valid_dhcp_cfg();
    TEST_ASSERT_TRUE(dks_cfg_validate(&cfg));

    /* Empty server_url allowed (unprovisioned) */
    cfg.server_url = "";
    TEST_ASSERT_TRUE(dks_cfg_validate(&cfg));

    /* Valid static IPv4 */
    cfg = valid_dhcp_cfg();
    cfg.eth_use_static = true;
    cfg.eth_ip = "192.0.2.50";
    cfg.eth_netmask = "255.255.255.0";
    cfg.eth_gateway = "192.0.2.1";
    cfg.eth_dns = "192.0.2.53";
    TEST_ASSERT_TRUE(dks_cfg_validate(&cfg));

    /* Invalid static IPv4 */
    cfg.eth_ip = "192.0.2.050";
    TEST_ASSERT_FALSE(dks_cfg_validate(&cfg));

    /* Fixed 19200 8N1 only (UD-F4 = A) */
    cfg = valid_dhcp_cfg();
    cfg.baud_rate = 9600;
    TEST_ASSERT_FALSE(dks_cfg_validate(&cfg));
    cfg.baud_rate = 115200;
    TEST_ASSERT_FALSE(dks_cfg_validate(&cfg));
    cfg.baud_rate = 19200;
    cfg.data_bits = 7;
    TEST_ASSERT_FALSE(dks_cfg_validate(&cfg));
    cfg.data_bits = 8;
    cfg.parity = 1;
    TEST_ASSERT_FALSE(dks_cfg_validate(&cfg));
    cfg.parity = 0;
    cfg.stop_bits = 2;
    TEST_ASSERT_FALSE(dks_cfg_validate(&cfg));

    /* Bad hostname / bad server_url */
    cfg = valid_dhcp_cfg();
    cfg.hostname = "-bad";
    TEST_ASSERT_FALSE(dks_cfg_validate(&cfg));
    cfg = valid_dhcp_cfg();
    cfg.server_url = "ws://bridge.example.com/api/bridge/v1";
    TEST_ASSERT_FALSE(dks_cfg_validate(&cfg));
}

void register_cfg_validate_tests(void)
{
    RUN_TEST(test_ipv4_strict_parser);
    RUN_TEST(test_cfg_validate_valid_and_invalid);
}

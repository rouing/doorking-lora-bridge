#include "dks_console_parse.h"
#include "unity.h"
#include <string.h>

static void test_console_parse_framing_and_ndjson(void)
{
    dks_console_cmd_t cmd;

    TEST_ASSERT_EQUAL(DKS_CMD_EMPTY, dks_console_parse("", true, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_EMPTY, dks_console_parse("   \t \r\n", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_NDJSON, dks_console_parse("{\"op\":\"info\"}", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_NDJSON, dks_console_parse("  \t {\"op\":\"configure\"}", true, &cmd));

    char long_line[260];
    memset(long_line, 'a', 257);
    long_line[257] = '\0';
    TEST_ASSERT_EQUAL(DKS_CMD_LINE_TOO_LONG, dks_console_parse(long_line, true, &cmd));
}

static void test_console_parse_wired_commands(void)
{
    dks_console_cmd_t cmd;

    TEST_ASSERT_EQUAL(DKS_CMD_HELP, dks_console_parse("HELP", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_HELP, dks_console_parse("?", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_HELP, dks_console_parse(" ? ", true, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_ID, dks_console_parse("id", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_CLAIM_CODE, dks_console_parse("Claim-Code", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_STATUS, dks_console_parse("status", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_RESTART, dks_console_parse("restart", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_LOG_ON, dks_console_parse("LOG ON", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_LOG_OFF, dks_console_parse("log off", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_LOGIN, dks_console_parse("login", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_LOGIN, dks_console_parse("LOGIN", true, &cmd));

    TEST_ASSERT_EQUAL(DKS_CMD_NET_SHOW, dks_console_parse("net", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_NET_DHCP, dks_console_parse("NET DHCP", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_NET_STATIC,
                      dks_console_parse("net static 10.0.0.5 255.255.255.0 10.0.0.1 1.1.1.1", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("10.0.0.5", cmd.args.net_static.ip);
    TEST_ASSERT_EQUAL_STRING("255.255.255.0", cmd.args.net_static.mask);
    TEST_ASSERT_TRUE(cmd.args.net_static.has_gw);
    TEST_ASSERT_EQUAL_STRING("10.0.0.1", cmd.args.net_static.gw);
    TEST_ASSERT_TRUE(cmd.args.net_static.has_dns);
    TEST_ASSERT_EQUAL_STRING("1.1.1.1", cmd.args.net_static.dns);

    TEST_ASSERT_EQUAL(DKS_CMD_NET_HOSTNAME, dks_console_parse("net hostname", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("", cmd.args.net_hostname.hostname);
    TEST_ASSERT_EQUAL(DKS_CMD_NET_HOSTNAME, dks_console_parse("net hostname gate-1", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("gate-1", cmd.args.net_hostname.hostname);

    TEST_ASSERT_EQUAL(DKS_CMD_NET_MDNS_HOSTNAME, dks_console_parse("net mdns hostname", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("", cmd.args.net_mdns_hostname.hostname);
    TEST_ASSERT_EQUAL(DKS_CMD_NET_MDNS_HOSTNAME, dks_console_parse("NET MDNS HOSTNAME foo", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("foo", cmd.args.net_mdns_hostname.hostname);
    TEST_ASSERT_EQUAL(DKS_CMD_NET_MDNS_ENABLE, dks_console_parse("net mdns enable", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_NET_MDNS_DISABLE, dks_console_parse("NET MDNS DISABLE", false, &cmd));

    TEST_ASSERT_EQUAL(DKS_CMD_SERVER_SHOW, dks_console_parse("server", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_SERVER_SET, dks_console_parse("server set wss://example.com/api/bridge/v1", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("wss://example.com/api/bridge/v1", cmd.args.server_set.url);
    TEST_ASSERT_EQUAL(DKS_CMD_SERVER_CLEAR, dks_console_parse("server clear", false, &cmd));

    TEST_ASSERT_EQUAL(DKS_CMD_RADIO_SHOW, dks_console_parse("radio", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_RADIO_RECOVER, dks_console_parse("radio recover", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_RADIO_AT, dks_console_parse("radio at at+ver at+pwr=22", false, &cmd));
    TEST_ASSERT_EQUAL_UINT(2, cmd.args.radio_at.count);
    TEST_ASSERT_EQUAL_STRING("at+ver", cmd.args.radio_at.cmds[0]);
    TEST_ASSERT_EQUAL_STRING("at+pwr=22", cmd.args.radio_at.cmds[1]);

    TEST_ASSERT_EQUAL(DKS_CMD_RESET_SETTINGS, dks_console_parse("reset-settings", false, &cmd));
    TEST_ASSERT_FALSE(cmd.args.reset.yes);
    TEST_ASSERT_EQUAL(DKS_CMD_RESET_SETTINGS, dks_console_parse("reset-settings --yes", false, &cmd));
    TEST_ASSERT_TRUE(cmd.args.reset.yes);

    TEST_ASSERT_EQUAL(DKS_CMD_FACTORY_RESET, dks_console_parse("factory-reset", false, &cmd));
    TEST_ASSERT_FALSE(cmd.args.reset.yes);
    TEST_ASSERT_EQUAL(DKS_CMD_FACTORY_RESET, dks_console_parse("factory-reset --YES", false, &cmd));
    TEST_ASSERT_TRUE(cmd.args.reset.yes);

    TEST_ASSERT_EQUAL(DKS_CMD_NTP_STATUS, dks_console_parse("ntp", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_NTP_STATUS, dks_console_parse("NTP STATUS", true, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_NTP_SERVER, dks_console_parse("ntp server time.cloudflare.com", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("time.cloudflare.com", cmd.args.ntp_server);
    TEST_ASSERT_EQUAL(DKS_CMD_NTP_SERVER, dks_console_parse("NTP SET 192.0.2.123", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("192.0.2.123", cmd.args.ntp_server);
    TEST_ASSERT_EQUAL(DKS_CMD_NTP_SERVER, dks_console_parse("ntp server default", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("", cmd.args.ntp_server);
    TEST_ASSERT_EQUAL(DKS_CMD_NTP_SERVER, dks_console_parse("NTP CLEAR", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("", cmd.args.ntp_server);
    TEST_ASSERT_EQUAL(DKS_CMD_NTP_ENABLE, dks_console_parse("ntp enable", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_NTP_DISABLE, dks_console_parse("NTP DISABLE", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_NTP_SYNC, dks_console_parse("ntp sync", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_NTP_TZ, dks_console_parse("ntp tz", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("", cmd.args.ntp_tz);
    TEST_ASSERT_EQUAL(DKS_CMD_NTP_TZ, dks_console_parse("NTP TZ America/Chicago", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("America/Chicago", cmd.args.ntp_tz);
    TEST_ASSERT_EQUAL(DKS_CMD_NTP_TZ, dks_console_parse("ntp tz CST6CDT,M3.2.0,M11.1.0", false, &cmd));
    TEST_ASSERT_EQUAL_STRING("CST6CDT,M3.2.0,M11.1.0", cmd.args.ntp_tz);
}

static void test_console_parse_wireless_gating(void)
{
    dks_console_cmd_t cmd;

    /* wireless_enabled = true (p4-wifi6) */
    TEST_ASSERT_EQUAL(DKS_CMD_WIFI_SHOW, dks_console_parse("wifi", true, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_WIFI_OFF, dks_console_parse("WIFI OFF", true, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_WIFI_SETUP, dks_console_parse("wifi setup", true, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_WIFI_SETUP, dks_console_parse("WIFI SETUP", true, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_UNKNOWN, dks_console_parse("setup-wifi", true, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_BLE_START, dks_console_parse("ble start", true, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_BLE_STOP, dks_console_parse("BLE STOP", true, &cmd));

    /* wireless_enabled = false (p4-eth): completely hidden -> DKS_CMD_UNKNOWN */
    TEST_ASSERT_EQUAL(DKS_CMD_UNKNOWN, dks_console_parse("wifi", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_UNKNOWN, dks_console_parse("wifi off", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_UNKNOWN, dks_console_parse("wifi setup", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_UNKNOWN, dks_console_parse("setup-wifi", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_UNKNOWN, dks_console_parse("ble start", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_UNKNOWN, dks_console_parse("ble stop", false, &cmd));
}

static void test_console_parse_invalid_args(void)
{
    dks_console_cmd_t cmd;

    TEST_ASSERT_EQUAL(DKS_CMD_UNKNOWN, dks_console_parse("bogus", true, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("help extra", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("? extra", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("net mdns", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("net mdns bogus", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("net mdns enable extra", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("net mdns hostname a b", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("net static 10.0.0.1", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("radio at", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS,
                      dks_console_parse("radio at c1 c2 c3 c4 c5 c6 c7 c8 c9", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("reset-settings --no", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("log maybe", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("login extra", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("ntp bogus", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("ntp status extra", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("ntp server", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("ntp set", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("ntp clear extra", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("ntp enable extra", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("ntp disable extra", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("ntp sync extra", false, &cmd));
    TEST_ASSERT_EQUAL(DKS_CMD_INVALID_ARGS, dks_console_parse("ntp tz a b", false, &cmd));
    TEST_ASSERT_EQUAL(
        DKS_CMD_INVALID_ARGS,
        dks_console_parse("ntp server 12345678901234567890123456789012345678901234567890123456789012345",
                          false, &cmd));
    TEST_ASSERT_EQUAL(
        DKS_CMD_INVALID_ARGS,
        dks_console_parse("ntp tz 12345678901234567890123456789012345678901234567890123456789012345",
                          false, &cmd));
}

void register_console_parse_tests(void)
{
    RUN_TEST(test_console_parse_framing_and_ndjson);
    RUN_TEST(test_console_parse_wired_commands);
    RUN_TEST(test_console_parse_wireless_gating);
    RUN_TEST(test_console_parse_invalid_args);
}

#include "dks_http_check.h"
#include "unity.h"

#include <string.h>

static void test_http_check_host_accepts_ip_and_mdns(void)
{
    char bare[64];

    TEST_ASSERT_TRUE(dks_http_check_host("192.168.1.42", "192.168.1.42", "dks-bridge", bare, sizeof(bare)));
    TEST_ASSERT_EQUAL_STRING("192.168.1.42", bare);

    TEST_ASSERT_TRUE(dks_http_check_host("192.168.1.42:80", "192.168.1.42", "dks-bridge", bare, sizeof(bare)));
    TEST_ASSERT_EQUAL_STRING("192.168.1.42", bare);

    TEST_ASSERT_TRUE(dks_http_check_host("DKS-Bridge.LOCAL", "192.168.1.42", "dks-bridge", bare, sizeof(bare)));
    TEST_ASSERT_EQUAL_STRING("dks-bridge.local", bare);

    TEST_ASSERT_TRUE(dks_http_check_host("dks-bridge.local:80", NULL, "dks-bridge", bare, sizeof(bare)));
    TEST_ASSERT_EQUAL_STRING("dks-bridge.local", bare);
}

static void test_http_check_host_rejects_rebinding_and_ports(void)
{
    char bare[64];

    TEST_ASSERT_FALSE(dks_http_check_host(NULL, "192.168.1.42", "dks-bridge", bare, sizeof(bare)));
    TEST_ASSERT_FALSE(dks_http_check_host("", "192.168.1.42", "dks-bridge", bare, sizeof(bare)));
    TEST_ASSERT_FALSE(dks_http_check_host("evil.com", "192.168.1.42", "dks-bridge", bare, sizeof(bare)));
    TEST_ASSERT_FALSE(dks_http_check_host("192.168.1.42:8080", "192.168.1.42", "dks-bridge", bare, sizeof(bare)));
    TEST_ASSERT_FALSE(dks_http_check_host("dks-bridge.local:443", "192.168.1.42", "dks-bridge", bare, sizeof(bare)));
    TEST_ASSERT_FALSE(dks_http_check_host("dks-bridge.local/path", "192.168.1.42", "dks-bridge", bare, sizeof(bare)));
    TEST_ASSERT_FALSE(dks_http_check_host("user@dks-bridge.local", "192.168.1.42", "dks-bridge", bare, sizeof(bare)));
}

static void test_http_check_origin_same_origin_only(void)
{
    TEST_ASSERT_TRUE(dks_http_check_origin(NULL, "192.168.1.42"));
    TEST_ASSERT_TRUE(dks_http_check_origin("", "192.168.1.42"));
    TEST_ASSERT_TRUE(dks_http_check_origin("http://192.168.1.42", "192.168.1.42"));
    TEST_ASSERT_TRUE(dks_http_check_origin("HTTP://192.168.1.42:80", "192.168.1.42"));
    TEST_ASSERT_TRUE(dks_http_check_origin("http://DKS-BRIDGE.local", "dks-bridge.local"));

    TEST_ASSERT_FALSE(dks_http_check_origin("https://192.168.1.42", "192.168.1.42"));
    TEST_ASSERT_FALSE(dks_http_check_origin("http://192.168.1.42:8080", "192.168.1.42"));
    TEST_ASSERT_FALSE(dks_http_check_origin("http://192.168.1.42/", "192.168.1.42"));
    TEST_ASSERT_FALSE(dks_http_check_origin("null", "192.168.1.42"));
    TEST_ASSERT_FALSE(dks_http_check_origin("http://evil.com", "192.168.1.42"));
    TEST_ASSERT_FALSE(dks_http_check_origin("http://192.168.1.42", NULL));
}

static void test_http_check_headers(void)
{
    TEST_ASSERT_TRUE(dks_http_check_json_content_type("application/json"));
    TEST_ASSERT_TRUE(dks_http_check_json_content_type("Application/JSON; charset=utf-8"));
    TEST_ASSERT_TRUE(dks_http_check_json_content_type("application/json ;charset=UTF-8"));
    TEST_ASSERT_FALSE(dks_http_check_json_content_type(NULL));
    TEST_ASSERT_FALSE(dks_http_check_json_content_type("text/plain"));
    TEST_ASSERT_FALSE(dks_http_check_json_content_type("application/jsonp"));

    TEST_ASSERT_TRUE(dks_http_check_bridge_header("1"));
    TEST_ASSERT_FALSE(dks_http_check_bridge_header(NULL));
    TEST_ASSERT_FALSE(dks_http_check_bridge_header(""));
    TEST_ASSERT_FALSE(dks_http_check_bridge_header("0"));
    TEST_ASSERT_FALSE(dks_http_check_bridge_header("1 "));
}

void register_http_check_tests(void)
{
    RUN_TEST(test_http_check_host_accepts_ip_and_mdns);
    RUN_TEST(test_http_check_host_rejects_rebinding_and_ports);
    RUN_TEST(test_http_check_origin_same_origin_only);
    RUN_TEST(test_http_check_headers);
}

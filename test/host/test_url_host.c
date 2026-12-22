#include "dks_url_host.h"
#include <string.h>
#include "unity.h"

static void test_url_valid_hosts_and_port_443(void)
{
    dks_wss_url_t parsed;

    TEST_ASSERT_TRUE(dks_url_parse_wss("wss://Bridge.Example.COM/api/bridge/v1", &parsed));
    TEST_ASSERT_EQUAL_STRING("bridge.example.com", parsed.host);
    TEST_ASSERT_EQUAL_UINT16(443, parsed.port);
    TEST_ASSERT_FALSE(parsed.has_port);

    TEST_ASSERT_TRUE(dks_url_parse_wss("wss://gate-1.internal:443/api/bridge/v1", &parsed));
    TEST_ASSERT_EQUAL_STRING("gate-1.internal", parsed.host);
    TEST_ASSERT_EQUAL_UINT16(443, parsed.port);
    TEST_ASSERT_TRUE(parsed.has_port);

    char signed_host[64];
    TEST_ASSERT_TRUE(dks_url_signed_host("wss://Example.ORG:443/api/bridge/v1",
                                         signed_host, sizeof(signed_host)));
    TEST_ASSERT_EQUAL_STRING("example.org", signed_host);
}

static void test_url_rejects_bad_scheme_port_path_and_chars(void)
{
    TEST_ASSERT_FALSE(dks_url_is_valid_wss(NULL));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss(""));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("ws://example.com/api/bridge/v1"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("https://example.com/api/bridge/v1"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://example.com:8443/api/bridge/v1"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://example.com:0443/api/bridge/v1"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://example.com:/api/bridge/v1"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://example.com"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://example.com/"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://example.com/api/bridge/v1/"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://example.com/api/bridge/v2"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://user@example.com/api/bridge/v1"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://example.com/api/bridge/v1?x=1"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://example.com/api/bridge/v1#frag"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://exam ple.com/api/bridge/v1"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://example.com/api/bridge/v1\n"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://.example.com/api/bridge/v1"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://example..com/api/bridge/v1"));
    TEST_ASSERT_FALSE(dks_url_is_valid_wss("wss://-example.com/api/bridge/v1"));
}

static void test_url_signed_host_buffer_too_small(void)
{
    char small[4];
    TEST_ASSERT_FALSE(dks_url_signed_host("wss://example.com/api/bridge/v1", small, sizeof(small)));
}

static void test_host_only_and_length_before_trailing_dot(void)
{
    dks_wss_url_t parsed;
    TEST_ASSERT_TRUE(dks_url_parse_host("Example.Test.:443", &parsed));
    TEST_ASSERT_EQUAL_STRING("example.test", parsed.host);
    TEST_ASSERT_TRUE(parsed.has_port);
    TEST_ASSERT_FALSE(dks_url_parse_host("wss://example.test/api/bridge/v1", NULL));
    TEST_ASSERT_FALSE(dks_url_parse_host("example.test:0443", NULL));

    char authority[DKS_URL_AUTHORITY_MAX + 1U];
    memset(authority, 'a', DKS_URL_HOST_MAX - 1U);
    memcpy(authority + DKS_URL_HOST_MAX - 1U, ":443", sizeof(":443"));
    TEST_ASSERT_TRUE(dks_url_parse_host(authority, &parsed));
    TEST_ASSERT_EQUAL_UINT(DKS_URL_HOST_MAX - 1U, strlen(parsed.host));

    memcpy(authority + DKS_URL_HOST_MAX - 1U, ".:443", sizeof(".:443"));
    TEST_ASSERT_FALSE(dks_url_parse_host(authority, NULL));
}

void register_url_host_tests(void)
{
    RUN_TEST(test_url_valid_hosts_and_port_443);
    RUN_TEST(test_url_rejects_bad_scheme_port_path_and_chars);
    RUN_TEST(test_url_signed_host_buffer_too_small);
    RUN_TEST(test_host_only_and_length_before_trailing_dot);
}

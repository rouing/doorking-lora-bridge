#include "dks_admin_req.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

static void test_admin_envelope_and_unknown_op(void)
{
    dks_admin_req_t req;
    dks_admin_parse_err_t err;

    /* Empty / oversized */
    TEST_ASSERT_FALSE(dks_admin_parse_request("", 0U, &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_request", err.code);

    char big[DKS_ADMIN_MAX_BYTES + 2];
    memset(big, ' ', sizeof(big) - 1U);
    big[sizeof(big) - 1U] = '\0';
    TEST_ASSERT_FALSE(dks_admin_parse_request(big, DKS_ADMIN_MAX_BYTES + 1U, &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_request", err.code);

    /* Wrong type / bad id */
    const char *bad_type = "{\"type\":\"hello\",\"id\":1,\"op\":\"status_get\"}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(bad_type, strlen(bad_type), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_request", err.code);

    const char *zero_id = "{\"type\":\"admin\",\"id\":0,\"op\":\"status_get\"}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(zero_id, strlen(zero_id), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_request", err.code);

    const char *overflow_id = "{\"type\":\"admin\",\"id\":2147483648,\"op\":\"status_get\"}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(overflow_id, strlen(overflow_id), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_request", err.code);

    const char *float_id = "{\"type\":\"admin\",\"id\":1.5,\"op\":\"status_get\"}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(float_id, strlen(float_id), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_request", err.code);

    /* Unknown op preserves id */
    const char *unk = "{\"type\":\"admin\",\"id\":42,\"op\":\"future_op\"}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(unk, strlen(unk), &req, &err));
    TEST_ASSERT_EQUAL_STRING("unknown_op", err.code);
    TEST_ASSERT_EQUAL_INT32(42, req.id);

    /* Valid simple ops + no-session check */
    const char *ok_status = "{\"type\":\"admin\",\"id\":2147483647,\"op\":\"status_get\"}";
    TEST_ASSERT_TRUE(dks_admin_parse_request(ok_status, strlen(ok_status), &req, &err));
    TEST_ASSERT_EQUAL_INT32(2147483647, req.id);
    TEST_ASSERT_EQUAL_INT(DKS_ADMIN_OP_STATUS_GET, req.op);
    TEST_ASSERT_FALSE(dks_admin_op_requires_no_session(req.op));

    TEST_ASSERT_FALSE(dks_admin_op_requires_no_session(DKS_ADMIN_OP_CONFIG_GET));
    TEST_ASSERT_FALSE(dks_admin_op_requires_no_session(DKS_ADMIN_OP_LOGS_GET));
    TEST_ASSERT_TRUE(dks_admin_op_requires_no_session(DKS_ADMIN_OP_CONFIG_SET));
    TEST_ASSERT_TRUE(dks_admin_op_requires_no_session(DKS_ADMIN_OP_RADIO_AT));
    TEST_ASSERT_TRUE(dks_admin_op_requires_no_session(DKS_ADMIN_OP_RADIO_RECOVER));
    TEST_ASSERT_TRUE(dks_admin_op_requires_no_session(DKS_ADMIN_OP_RESTART));
}

static void test_admin_4096_byte_request_accepted(void)
{
    dks_admin_req_t req;
    dks_admin_parse_err_t err;

    /* Exactly 4096 bytes with trailing spaces is accepted */
    char exact[DKS_ADMIN_MAX_BYTES + 1];
    const char *prefix = "{\"type\":\"admin\",\"id\":7,\"op\":\"config_get\"}";
    size_t plen = strlen(prefix);
    memcpy(exact, prefix, plen);
    memset(exact + plen, ' ', DKS_ADMIN_MAX_BYTES - plen);
    exact[DKS_ADMIN_MAX_BYTES] = '\0';

    TEST_ASSERT_TRUE(dks_admin_parse_request(exact, DKS_ADMIN_MAX_BYTES, &req, &err));
    TEST_ASSERT_EQUAL_INT32(7, req.id);
    TEST_ASSERT_EQUAL_INT(DKS_ADMIN_OP_CONFIG_GET, req.op);
}

static void test_admin_config_set_validation(void)
{
    dks_admin_req_t req;
    dks_admin_parse_err_t err;

    const char *good = "{\"type\":\"admin\",\"id\":10,\"op\":\"config_set\","
                       "\"hostname\":\"gate-bridge-01\","
                       "\"ethUseStatic\":true,"
                       "\"ethIp\":\"192.0.2.10\","
                       "\"ethNetmask\":\"255.255.255.0\","
                       "\"ethGateway\":\"192.0.2.1\","
                       "\"ethDns\":\"192.0.2.53\","
                       "\"serverHost\":\"bridge.example.com:443\"}";
    TEST_ASSERT_TRUE(dks_admin_parse_request(good, strlen(good), &req, &err));
    TEST_ASSERT_TRUE(req.has_hostname);
    TEST_ASSERT_EQUAL_STRING("gate-bridge-01", req.hostname);
    TEST_ASSERT_TRUE(req.has_eth_use_static);
    TEST_ASSERT_TRUE(req.eth_use_static);
    TEST_ASSERT_TRUE(req.has_eth_ip);
    TEST_ASSERT_EQUAL_STRING("192.0.2.10", req.eth_ip);
    TEST_ASSERT_TRUE(req.has_server_host);
    TEST_ASSERT_EQUAL_STRING("bridge.example.com:443", req.server_host);

    /* Invalid hostname (uppercase / leading dash / >32 chars) */
    const char *bad_host = "{\"type\":\"admin\",\"id\":11,\"op\":\"config_set\",\"hostname\":\"Gate1\"}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(bad_host, strlen(bad_host), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("hostname", err.field);

    const char *bad_host_dash = "{\"type\":\"admin\",\"id\":11,\"op\":\"config_set\",\"hostname\":\"-bad\"}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(bad_host_dash, strlen(bad_host_dash), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("hostname", err.field);

    /* Invalid ethUseStatic */
    const char *bad_bool = "{\"type\":\"admin\",\"id\":12,\"op\":\"config_set\",\"ethUseStatic\":\"yes\"}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(bad_bool, strlen(bad_bool), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("ethUseStatic", err.field);

    /* Invalid IPv4 */
    const char *bad_ip = "{\"type\":\"admin\",\"id\":13,\"op\":\"config_set\",\"ethIp\":\"192.0.2.01\"}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(bad_ip, strlen(bad_ip), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("ethIp", err.field);

    /* A full URL is not a server host. */
    const char *bad_url =
        "{\"type\":\"admin\",\"id\":14,\"op\":\"config_set\",\"serverHost\":\"wss://example.com/api/bridge/v1\"}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(bad_url, strlen(bad_url), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("serverHost", err.field);

    /* Empty ethGateway and ethDns are accepted */
    const char *empty_gw_dns = "{\"type\":\"admin\",\"id\":15,\"op\":\"config_set\","
                               "\"ethGateway\":\"\",\"ethDns\":\"\"}";
    TEST_ASSERT_TRUE(dks_admin_parse_request(empty_gw_dns, strlen(empty_gw_dns), &req, &err));
    TEST_ASSERT_TRUE(req.has_eth_gateway);
    TEST_ASSERT_EQUAL_STRING("", req.eth_gateway);
    TEST_ASSERT_TRUE(req.has_eth_dns);
    TEST_ASSERT_EQUAL_STRING("", req.eth_dns);

    char long_host_req[256];
    char long_host[DKS_URL_HOST_MAX + 1U];
    memset(long_host, 'a', DKS_URL_HOST_MAX);
    long_host[DKS_URL_HOST_MAX] = '\0';
    snprintf(long_host_req, sizeof(long_host_req),
             "{\"type\":\"admin\",\"id\":16,\"op\":\"config_set\",\"serverHost\":\"%s\"}", long_host);
    TEST_ASSERT_FALSE(dks_admin_parse_request(long_host_req, strlen(long_host_req), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("serverHost", err.field);
}

static void test_admin_radio_at_validation_and_budget(void)
{
    dks_admin_req_t req;
    dks_admin_parse_err_t err;

    const char *good = "{\"type\":\"admin\",\"id\":20,\"op\":\"radio_at\",\"commands\":[\"at+sf=7\",\"AT+VER\"]}";
    TEST_ASSERT_TRUE(dks_admin_parse_request(good, strlen(good), &req, &err));
    TEST_ASSERT_EQUAL_UINT(2U, req.cmd_count);
    TEST_ASSERT_EQUAL_STRING("AT+SF=7", req.cmds[0]);
    TEST_ASSERT_EQUAL_STRING("AT+VER", req.cmds[1]);

    /* Refused command reports index */
    const char *bad_cmd =
        "{\"type\":\"admin\",\"id\":21,\"op\":\"radio_at\",\"commands\":[\"AT+SF=7\",\"AT+BAUD=19200\"]}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(bad_cmd, strlen(bad_cmd), &req, &err));
    TEST_ASSERT_EQUAL_STRING("radio_command_rejected", err.code);
    TEST_ASSERT_EQUAL_INT(1, err.index);

    /* >5 VER/HELP exceeds 20s RCT budget on default echo-confirm profile (9100 + 6*2000 = 21100) at index 5 */
    const char *over_budget =
        "{\"type\":\"admin\",\"id\":22,\"op\":\"radio_at\","
        "\"commands\":[\"AT+VER\",\"AT+VER\",\"AT+VER\",\"AT+VER\",\"AT+VER\",\"AT+VER\",\"AT+HELP\"]}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(over_budget, strlen(over_budget), &req, &err));
    TEST_ASSERT_EQUAL_STRING("radio_command_rejected", err.code);
    TEST_ASSERT_EQUAL_INT(5, err.index);

    /* Empty commands array */
    const char *empty_cmds = "{\"type\":\"admin\",\"id\":23,\"op\":\"radio_at\",\"commands\":[]}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(empty_cmds, strlen(empty_cmds), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("commands", err.field);
}

static void test_admin_logs_get_bounds(void)
{
    dks_admin_req_t req;
    dks_admin_parse_err_t err;

    const char *defaults = "{\"type\":\"admin\",\"id\":30,\"op\":\"logs_get\"}";
    TEST_ASSERT_TRUE(dks_admin_parse_request(defaults, strlen(defaults), &req, &err));
    TEST_ASSERT_EQUAL_UINT32(0U, req.since);
    TEST_ASSERT_EQUAL_UINT16(1024U, req.max);

    const char *bounds = "{\"type\":\"admin\",\"id\":31,\"op\":\"logs_get\",\"since\":4294967295,\"max\":2048}";
    TEST_ASSERT_TRUE(dks_admin_parse_request(bounds, strlen(bounds), &req, &err));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, req.since);
    TEST_ASSERT_EQUAL_UINT16(2048U, req.max);

    const char *bad_max0 = "{\"type\":\"admin\",\"id\":32,\"op\":\"logs_get\",\"max\":0}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(bad_max0, strlen(bad_max0), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("max", err.field);

    const char *bad_max_hi = "{\"type\":\"admin\",\"id\":33,\"op\":\"logs_get\",\"max\":2049}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(bad_max_hi, strlen(bad_max_hi), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("max", err.field);

    const char *bad_since = "{\"type\":\"admin\",\"id\":34,\"op\":\"logs_get\",\"since\":-1}";
    TEST_ASSERT_FALSE(dks_admin_parse_request(bad_since, strlen(bad_since), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("since", err.field);
}

static void test_admin_build_error_and_trimming(void)
{
    char out[DKS_ADMIN_MAX_BYTES + 1];

    TEST_ASSERT_TRUE(dks_admin_build_error(99, "radio_command_rejected", NULL, 2, out, sizeof(out)));
    TEST_ASSERT_NOT_NULL(strstr(out, "\"type\":\"admin_result\""));
    TEST_ASSERT_NOT_NULL(strstr(out, "\"id\":99"));
    TEST_ASSERT_NOT_NULL(strstr(out, "\"ok\":false"));
    TEST_ASSERT_NOT_NULL(strstr(out, "\"error\":\"radio_command_rejected\""));
    TEST_ASSERT_NOT_NULL(strstr(out, "\"index\":2"));
    TEST_ASSERT_NULL(strstr(out, "\"field\""));

    /* Trimming "text" field to <= 4096 bytes */
    char huge_text[5001];
    memset(huge_text, 'A', 5000);
    huge_text[5000] = '\0';
    cJSON *log_res = cJSON_CreateObject();
    cJSON_AddStringToObject(log_res, "type", "admin_result");
    cJSON_AddNumberToObject(log_res, "id", 100);
    cJSON_AddBoolToObject(log_res, "ok", 1);
    cJSON_AddStringToObject(log_res, "text", huge_text);

    TEST_ASSERT_TRUE(dks_admin_serialize_trimmed(log_res, out, sizeof(out)));
    TEST_ASSERT_LESS_OR_EQUAL_UINT(DKS_ADMIN_MAX_BYTES, strlen(out));
    cJSON *parsed = cJSON_Parse(out);
    TEST_ASSERT_NOT_NULL(parsed);
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(parsed, "text");
    TEST_ASSERT_TRUE(cJSON_IsString(t));
    TEST_ASSERT_GREATER_THAN_UINT(3900U, strlen(t->valuestring));
    cJSON_Delete(parsed);
    cJSON_Delete(log_res);

    /* Trimming "results"[*]."reply" strings to <= 4096 bytes */
    char huge_reply[1201];
    memset(huge_reply, 'R', 1200);
    huge_reply[1200] = '\0';
    cJSON *radio_res = cJSON_CreateObject();
    cJSON_AddStringToObject(radio_res, "type", "admin_result");
    cJSON_AddNumberToObject(radio_res, "id", 101);
    cJSON_AddBoolToObject(radio_res, "ok", 1);
    cJSON *arr = cJSON_AddArrayToObject(radio_res, "results");
    for (int i = 0; i < 6; i++) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "command", "AT+VER");
        cJSON_AddStringToObject(item, "reply", huge_reply);
        cJSON_AddBoolToObject(item, "ok", 1);
        cJSON_AddItemToArray(arr, item);
    }

    TEST_ASSERT_TRUE(dks_admin_serialize_trimmed(radio_res, out, sizeof(out)));
    TEST_ASSERT_LESS_OR_EQUAL_UINT(DKS_ADMIN_MAX_BYTES, strlen(out));
    parsed = cJSON_Parse(out);
    TEST_ASSERT_NOT_NULL(parsed);
    cJSON_Delete(parsed);
    cJSON_Delete(radio_res);
}

static void test_admin_local_auth_grant_and_user_set(void)
{
    dks_admin_req_t req;
    dks_admin_parse_err_t err;

    const char *salt_b64 = "AAECAwQFBgcICQoLDA0ODw==";
    char ver_b64[513];
    for (size_t i = 0U; i < 128U; i++) {
        memcpy(ver_b64 + i * 4U, "QUFB", 4U);
    }
    ver_b64[512] = '\0';

    char json[1024];

    /* Valid local_auth_grant with default ttlS = 300 */
    snprintf(json, sizeof(json),
             "{\"type\":\"admin\",\"id\":40,\"op\":\"local_auth_grant\","
             "\"grantId\":\"gr-123\",\"saltB64\":\"%s\",\"verifierB64\":\"%s\"}",
             salt_b64, ver_b64);
    TEST_ASSERT_TRUE(dks_admin_parse_request(json, strlen(json), &req, &err));
    TEST_ASSERT_EQUAL_INT(DKS_ADMIN_OP_LOCAL_AUTH_GRANT, req.op);
    TEST_ASSERT_FALSE(dks_admin_op_requires_no_session(req.op));
    TEST_ASSERT_EQUAL_STRING("gr-123", req.grant_id);
    TEST_ASSERT_EQUAL_UINT32(300U, req.ttl_s);
    TEST_ASSERT_EQUAL_UINT8(0x0FU, req.sec2_salt[15]);
    TEST_ASSERT_EQUAL_UINT8(0x41U, req.sec2_verifier[383]);

    /* Explicit ttlS bounds (30..600) */
    snprintf(json, sizeof(json),
             "{\"type\":\"admin\",\"id\":41,\"op\":\"local_auth_grant\","
             "\"grantId\":\"gr-124\",\"saltB64\":\"%s\",\"verifierB64\":\"%s\",\"ttlS\":29}",
             salt_b64, ver_b64);
    TEST_ASSERT_FALSE(dks_admin_parse_request(json, strlen(json), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("ttlS", err.field);

    /* Bad saltB64 -> invalid_sec2_params */
    snprintf(json, sizeof(json),
             "{\"type\":\"admin\",\"id\":42,\"op\":\"local_auth_grant\","
             "\"grantId\":\"gr-125\",\"saltB64\":\"short\",\"verifierB64\":\"%s\"}",
             ver_b64);
    TEST_ASSERT_FALSE(dks_admin_parse_request(json, strlen(json), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_sec2_params", err.code);
    TEST_ASSERT_EQUAL_STRING("saltB64", err.field);

    /* Valid local_user_set */
    snprintf(json, sizeof(json),
             "{\"type\":\"admin\",\"id\":43,\"op\":\"local_user_set\","
             "\"username\":\"dks-local\",\"saltB64\":\"%s\",\"verifierB64\":\"%s\",\"generation\":2}",
             salt_b64, ver_b64);
    TEST_ASSERT_TRUE(dks_admin_parse_request(json, strlen(json), &req, &err));
    TEST_ASSERT_EQUAL_INT(DKS_ADMIN_OP_LOCAL_USER_SET, req.op);
    TEST_ASSERT_FALSE(dks_admin_op_requires_no_session(req.op));
    TEST_ASSERT_EQUAL_STRING("dks-local", req.username);
    TEST_ASSERT_EQUAL_UINT32(2U, req.generation);

    /* generation == 0 -> invalid_sec2_params */
    snprintf(json, sizeof(json),
             "{\"type\":\"admin\",\"id\":44,\"op\":\"local_user_set\","
             "\"username\":\"dks-local\",\"saltB64\":\"%s\",\"verifierB64\":\"%s\",\"generation\":0}",
             salt_b64, ver_b64);
    TEST_ASSERT_FALSE(dks_admin_parse_request(json, strlen(json), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_sec2_params", err.code);
    TEST_ASSERT_EQUAL_STRING("generation", err.field);

    /* Bad verifierB64 -> invalid_sec2_params */
    snprintf(json, sizeof(json),
             "{\"type\":\"admin\",\"id\":45,\"op\":\"local_user_set\","
             "\"username\":\"dks-local\",\"saltB64\":\"%s\",\"verifierB64\":\"bad!\",\"generation\":1}",
             salt_b64);
    TEST_ASSERT_FALSE(dks_admin_parse_request(json, strlen(json), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_sec2_params", err.code);
    TEST_ASSERT_EQUAL_STRING("verifierB64", err.field);
}

static void test_admin_ota_ops(void)
{
    dks_admin_req_t req;
    dks_admin_parse_err_t err;
    const char *sha = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    char json[1024];

    /* Valid ota_start without pqSig */
    snprintf(json, sizeof(json),
             "{\"type\":\"admin\",\"id\":50,\"op\":\"ota_start\","
             "\"releaseId\":\"rel-1\",\"version\":\"1.2.0\",\"boardVariant\":\"p4-eth\","
             "\"sha256\":\"%s\",\"size\":1048576,\"otaToken\":\"tok_abc_123\"}",
             sha);
    TEST_ASSERT_TRUE(dks_admin_parse_request(json, strlen(json), &req, &err));
    TEST_ASSERT_EQUAL_INT(DKS_ADMIN_OP_OTA_START, req.op);
    TEST_ASSERT_TRUE(dks_admin_op_requires_no_session(req.op));
    TEST_ASSERT_EQUAL_STRING("rel-1", req.ota_release_id);
    TEST_ASSERT_EQUAL_STRING("1.2.0", req.ota_version);
    TEST_ASSERT_EQUAL_STRING("p4-eth", req.ota_board_variant);
    TEST_ASSERT_EQUAL_UINT32(1048576U, req.ota_size);
    TEST_ASSERT_EQUAL_STRING("tok_abc_123", req.ota_token);
    TEST_ASSERT_FALSE(req.has_pq_sig);

    /* Valid ota_start with pqSig */
    snprintf(json, sizeof(json),
             "{\"type\":\"admin\",\"id\":51,\"op\":\"ota_start\","
             "\"releaseId\":\"rel-2\",\"version\":\"1.2.1\",\"boardVariant\":\"p4-wifi6\","
             "\"sha256\":\"%s\",\"size\":2048,\"otaToken\":\"tok2\","
             "\"pqSig\":{\"alg\":\"ml-dsa-65\",\"keyId\":\"k1\",\"sigB64\":\"AAAA\"}}",
             sha);
    TEST_ASSERT_TRUE(dks_admin_parse_request(json, strlen(json), &req, &err));
    TEST_ASSERT_TRUE(req.has_pq_sig);
    TEST_ASSERT_EQUAL_STRING("ml-dsa-65", req.ota_pq_alg);

    /* Reject url / urlPath */
    snprintf(json, sizeof(json),
             "{\"type\":\"admin\",\"id\":52,\"op\":\"ota_start\","
             "\"url\":\"https://evil.example/fw.bin\","
             "\"releaseId\":\"rel-1\",\"version\":\"1.2.0\",\"boardVariant\":\"p4-eth\","
             "\"sha256\":\"%s\",\"size\":2048,\"otaToken\":\"tok\"}",
             sha);
    TEST_ASSERT_FALSE(dks_admin_parse_request(json, strlen(json), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("url", err.field);

    snprintf(json, sizeof(json),
             "{\"type\":\"admin\",\"id\":53,\"op\":\"ota_start\","
             "\"urlPath\":\"/evil\","
             "\"releaseId\":\"rel-1\",\"version\":\"1.2.0\",\"boardVariant\":\"p4-eth\","
             "\"sha256\":\"%s\",\"size\":2048,\"otaToken\":\"tok\"}",
             sha);
    TEST_ASSERT_FALSE(dks_admin_parse_request(json, strlen(json), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("urlPath", err.field);

    /* Missing boardVariant -> invalid_field field=boardVariant */
    snprintf(json, sizeof(json),
             "{\"type\":\"admin\",\"id\":54,\"op\":\"ota_start\","
             "\"releaseId\":\"rel-1\",\"version\":\"1.2.0\","
             "\"sha256\":\"%s\",\"size\":2048,\"otaToken\":\"tok\"}",
             sha);
    TEST_ASSERT_FALSE(dks_admin_parse_request(json, strlen(json), &req, &err));
    TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    TEST_ASSERT_EQUAL_STRING("boardVariant", err.field);

    /* Invalid releaseId -> ota_invalid_release */
    snprintf(json, sizeof(json),
             "{\"type\":\"admin\",\"id\":55,\"op\":\"ota_start\","
             "\"releaseId\":\"../bad\",\"version\":\"1.2.0\",\"boardVariant\":\"p4-eth\","
             "\"sha256\":\"%s\",\"size\":2048,\"otaToken\":\"tok\"}",
             sha);
    TEST_ASSERT_FALSE(dks_admin_parse_request(json, strlen(json), &req, &err));
    TEST_ASSERT_EQUAL_STRING("ota_invalid_release", err.code);

    /* ota_status & ota_abort */
    const char *st_json = "{\"type\":\"admin\",\"id\":56,\"op\":\"ota_status\"}";
    TEST_ASSERT_TRUE(dks_admin_parse_request(st_json, strlen(st_json), &req, &err));
    TEST_ASSERT_EQUAL_INT(DKS_ADMIN_OP_OTA_STATUS, req.op);
    TEST_ASSERT_FALSE(dks_admin_op_requires_no_session(req.op));

    const char *ab_json = "{\"type\":\"admin\",\"id\":57,\"op\":\"ota_abort\",\"releaseId\":\"rel-1\"}";
    TEST_ASSERT_TRUE(dks_admin_parse_request(ab_json, strlen(ab_json), &req, &err));
    TEST_ASSERT_EQUAL_INT(DKS_ADMIN_OP_OTA_ABORT, req.op);
    TEST_ASSERT_TRUE(req.has_ota_release_id);
    TEST_ASSERT_EQUAL_STRING("rel-1", req.ota_release_id);

    const char *ab_no_id = "{\"type\":\"admin\",\"id\":58,\"op\":\"ota_abort\"}";
    TEST_ASSERT_TRUE(dks_admin_parse_request(ab_no_id, strlen(ab_no_id), &req, &err));
    TEST_ASSERT_FALSE(req.has_ota_release_id);
}

static bool parse_json(const char *json, dks_admin_req_t *req, dks_admin_parse_err_t *err)
{
    return dks_admin_parse_request(json, strlen(json), req, err);
}

static void test_admin_config_set_device_fields(void)
{
    dks_admin_req_t req;
    dks_admin_parse_err_t err;

    TEST_ASSERT_TRUE(parse_json("{\"type\":\"admin\",\"id\":70,\"op\":\"config_set\",\"mdnsEnabled\":false,"
                                "\"mdnsHostname\":\"bridge-1\",\"dnsPrimary\":\"1.1.1.1\",\"dnsBackup\":\"\","
                                "\"ethPhyMode\":4,\"watchdogEnabled\":true,\"watchdogTimeoutS\":120,"
                                "\"ntpEnabled\":true,\"ntpServer\":\"pool.ntp.org\",\"timezone\":\"America/New_York\","
                                "\"syslogEnabled\":true,\"syslogHost\":\"10.0.0.5\",\"syslogPort\":65535}",
                                &req, &err));
    TEST_ASSERT_TRUE(req.has_mdns_enabled);
    TEST_ASSERT_FALSE(req.mdns_enabled);
    TEST_ASSERT_EQUAL_STRING("bridge-1", req.mdns_hostname);
    TEST_ASSERT_TRUE(req.has_dns_primary);
    TEST_ASSERT_EQUAL_STRING("1.1.1.1", req.dns_primary);
    TEST_ASSERT_TRUE(req.has_dns_backup);
    TEST_ASSERT_EQUAL_STRING("", req.dns_backup);
    TEST_ASSERT_EQUAL_UINT8(4, req.eth_phy_mode);
    TEST_ASSERT_TRUE(req.watchdog_enabled);
    TEST_ASSERT_EQUAL_UINT32(120U, req.watchdog_timeout_s);
    TEST_ASSERT_EQUAL_STRING("pool.ntp.org", req.ntp_server);
    TEST_ASSERT_EQUAL_STRING("America/New_York", req.timezone);
    TEST_ASSERT_EQUAL_UINT16(65535, req.syslog_port);
    TEST_ASSERT_EQUAL_STRING("10.0.0.5", req.syslog_host);

    /* Empty mdnsHostname (inherit) / empty ntpServer / syslogHost accepted */
    TEST_ASSERT_TRUE(parse_json("{\"type\":\"admin\",\"id\":71,\"op\":\"config_set\",\"mdnsHostname\":\"\","
                                "\"ntpServer\":\"\",\"syslogHost\":\"\"}",
                                &req, &err));
    TEST_ASSERT_TRUE(req.has_mdns_hostname && req.has_ntp_server && req.has_syslog_host);

    static const struct {
        const char *frag;
        const char *field;
    } bad[] = {
        {"\"mdnsEnabled\":1", "mdnsEnabled"},
        {"\"mdnsHostname\":\"Bad_Name\"", "mdnsHostname"},
        {"\"dnsPrimary\":\"999.1.1.1\"", "dnsPrimary"},
        {"\"dnsBackup\":\"nope\"", "dnsBackup"},
        {"\"ethPhyMode\":5", "ethPhyMode"},
        {"\"ethPhyMode\":-1", "ethPhyMode"},
        {"\"watchdogEnabled\":\"yes\"", "watchdogEnabled"},
        {"\"watchdogTimeoutS\":119", "watchdogTimeoutS"},
        {"\"watchdogTimeoutS\":3601", "watchdogTimeoutS"},
        {"\"ntpEnabled\":null", "ntpEnabled"},
        {"\"ntpServer\":\"bad host!\"", "ntpServer"},
        {"\"ntpServer\":\"-lead.example\"", "ntpServer"},
        {"\"timezone\":\"\"", "timezone"},
        {"\"timezone\":\"0123456789012345678901234567890123456789012345678901234567890123\"", "timezone"},
        {"\"syslogEnabled\":0", "syslogEnabled"},
        {"\"syslogHost\":\"a b\"", "syslogHost"},
        {"\"syslogPort\":0", "syslogPort"},
        {"\"syslogPort\":65536", "syslogPort"},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char json[256];
        snprintf(json, sizeof(json), "{\"type\":\"admin\",\"id\":72,\"op\":\"config_set\",%s}", bad[i].frag);
        TEST_ASSERT_FALSE_MESSAGE(parse_json(json, &req, &err), bad[i].frag);
        TEST_ASSERT_EQUAL_STRING(bad[i].field, err.field);
        TEST_ASSERT_EQUAL_STRING("invalid_field", err.code);
    }
}

static void test_admin_device_control_ops(void)
{
    dks_admin_req_t req;
    dks_admin_parse_err_t err;

    /* ble_set */
    TEST_ASSERT_TRUE(parse_json("{\"type\":\"admin\",\"id\":80,\"op\":\"ble_set\",\"enabled\":true}", &req, &err));
    TEST_ASSERT_EQUAL_INT(DKS_ADMIN_OP_BLE_SET, req.op);
    TEST_ASSERT_TRUE(req.ble_enabled);
    TEST_ASSERT_FALSE(parse_json("{\"type\":\"admin\",\"id\":80,\"op\":\"ble_set\"}", &req, &err));
    TEST_ASSERT_EQUAL_STRING("enabled", err.field);
    TEST_ASSERT_FALSE(parse_json("{\"type\":\"admin\",\"id\":80,\"op\":\"ble_set\",\"enabled\":1}", &req, &err));

    /* rtc_get / rtc_set */
    TEST_ASSERT_TRUE(parse_json("{\"type\":\"admin\",\"id\":81,\"op\":\"rtc_get\"}", &req, &err));
    TEST_ASSERT_EQUAL_INT(DKS_ADMIN_OP_RTC_GET, req.op);
    TEST_ASSERT_TRUE(parse_json("{\"type\":\"admin\",\"id\":82,\"op\":\"rtc_set\",\"epoch\":1700000000}", &req, &err));
    TEST_ASSERT_EQUAL_INT64(1700000000LL, req.rtc_epoch);
    TEST_ASSERT_TRUE(parse_json("{\"type\":\"admin\",\"id\":82,\"op\":\"rtc_set\",\"epoch\":4102444800}", &req, &err));
    TEST_ASSERT_EQUAL_INT64(4102444800LL, req.rtc_epoch);
    TEST_ASSERT_FALSE(parse_json("{\"type\":\"admin\",\"id\":82,\"op\":\"rtc_set\",\"epoch\":1699999999}", &req, &err));
    TEST_ASSERT_EQUAL_STRING("epoch", err.field);
    TEST_ASSERT_FALSE(parse_json("{\"type\":\"admin\",\"id\":82,\"op\":\"rtc_set\",\"epoch\":4102444801}", &req, &err));
    TEST_ASSERT_FALSE(
        parse_json("{\"type\":\"admin\",\"id\":82,\"op\":\"rtc_set\",\"epoch\":1700000000.5}", &req, &err));
    TEST_ASSERT_FALSE(
        parse_json("{\"type\":\"admin\",\"id\":82,\"op\":\"rtc_set\",\"epoch\":\"1700000000\"}", &req, &err));
    TEST_ASSERT_FALSE(parse_json("{\"type\":\"admin\",\"id\":82,\"op\":\"rtc_set\"}", &req, &err));

    /* loglevel_set */
    TEST_ASSERT_TRUE(parse_json(
        "{\"type\":\"admin\",\"id\":83,\"op\":\"loglevel_set\",\"tag\":\"ws_link\",\"level\":\"debug\"}", &req, &err));
    TEST_ASSERT_EQUAL_STRING("ws_link", req.log_tag);
    TEST_ASSERT_EQUAL_STRING("debug", req.log_level);
    TEST_ASSERT_TRUE(parse_json(
        "{\"type\":\"admin\",\"id\":83,\"op\":\"loglevel_set\",\"tag\":\"*\",\"level\":\"verbose\"}", &req, &err));
    TEST_ASSERT_FALSE(parse_json(
        "{\"type\":\"admin\",\"id\":83,\"op\":\"loglevel_set\",\"tag\":\"\",\"level\":\"info\"}", &req, &err));
    TEST_ASSERT_EQUAL_STRING("tag", err.field);
    TEST_ASSERT_FALSE(parse_json("{\"type\":\"admin\",\"id\":83,\"op\":\"loglevel_set\",\"tag\":"
                                 "\"0123456789012345678901234567890x\",\"level\":\"info\"}",
                                 &req, &err));
    TEST_ASSERT_EQUAL_STRING("tag", err.field);
    TEST_ASSERT_FALSE(parse_json(
        "{\"type\":\"admin\",\"id\":83,\"op\":\"loglevel_set\",\"tag\":\"a\\u0001b\",\"level\":\"info\"}", &req, &err));
    TEST_ASSERT_FALSE(parse_json(
        "{\"type\":\"admin\",\"id\":83,\"op\":\"loglevel_set\",\"tag\":\"x\",\"level\":\"trace\"}", &req, &err));
    TEST_ASSERT_EQUAL_STRING("level", err.field);

    /* coredump_get */
    TEST_ASSERT_TRUE(parse_json("{\"type\":\"admin\",\"id\":84,\"op\":\"coredump_get\"}", &req, &err));
    TEST_ASSERT_EQUAL_UINT32(0U, req.cd_offset);
    TEST_ASSERT_EQUAL_UINT32(2048U, req.cd_max_bytes);
    TEST_ASSERT_FALSE(req.cd_erase);
    TEST_ASSERT_TRUE(parse_json(
        "{\"type\":\"admin\",\"id\":84,\"op\":\"coredump_get\",\"offset\":4096,\"maxBytes\":100000}", &req, &err));
    TEST_ASSERT_EQUAL_UINT32(4096U, req.cd_offset);
    TEST_ASSERT_EQUAL_UINT32(2048U, req.cd_max_bytes);
    TEST_ASSERT_TRUE(parse_json("{\"type\":\"admin\",\"id\":84,\"op\":\"coredump_get\",\"maxBytes\":0}", &req, &err));
    TEST_ASSERT_EQUAL_UINT32(1U, req.cd_max_bytes);
    TEST_ASSERT_TRUE(parse_json("{\"type\":\"admin\",\"id\":84,\"op\":\"coredump_get\",\"erase\":true}", &req, &err));
    TEST_ASSERT_TRUE(req.cd_erase);
    TEST_ASSERT_FALSE(
        parse_json("{\"type\":\"admin\",\"id\":84,\"op\":\"coredump_get\",\"erase\":\"yes\"}", &req, &err));
    TEST_ASSERT_EQUAL_STRING("erase", err.field);
    TEST_ASSERT_FALSE(parse_json("{\"type\":\"admin\",\"id\":84,\"op\":\"coredump_get\",\"offset\":-1}", &req, &err));
    TEST_ASSERT_EQUAL_STRING("offset", err.field);
}

void register_admin_req_tests(void)
{
    RUN_TEST(test_admin_envelope_and_unknown_op);
    RUN_TEST(test_admin_4096_byte_request_accepted);
    RUN_TEST(test_admin_config_set_validation);
    RUN_TEST(test_admin_radio_at_validation_and_budget);
    RUN_TEST(test_admin_logs_get_bounds);
    RUN_TEST(test_admin_build_error_and_trimming);
    RUN_TEST(test_admin_local_auth_grant_and_user_set);
    RUN_TEST(test_admin_ota_ops);
    RUN_TEST(test_admin_config_set_device_fields);
    RUN_TEST(test_admin_device_control_ops);
}

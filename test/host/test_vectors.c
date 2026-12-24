#include "cJSON.h"
#include "dks_claim_code.h"
#include "dks_proto_msg.h"
#include "dks_url_host.h"
#include "unity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint32_t k_vec_sha256_k[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

static uint32_t vec_rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32U - n)); }

static bool vec_sha256(void *ctx, const uint8_t *data, size_t len, uint8_t digest[32])
{
    (void)ctx;
    uint32_t h[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU, 0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
    };
    uint8_t block[128];
    memset(block, 0, sizeof(block));
    if (len > 119U) {
        return false;
    }
    memcpy(block, data, len);
    block[len] = 0x80U;
    size_t total_blocks = (len + 9U <= 64U) ? 1U : 2U;
    uint64_t bit_len = (uint64_t)len * 8ULL;
    size_t len_off = total_blocks * 64U - 8U;
    for (size_t i = 0; i < 8U; i++) {
        block[len_off + i] = (uint8_t)((bit_len >> (56U - 8U * i)) & 0xFFU);
    }
    for (size_t b = 0; b < total_blocks; b++) {
        uint32_t w[64];
        const uint8_t *p = block + b * 64U;
        for (size_t i = 0; i < 16U; i++) {
            w[i] = ((uint32_t)p[i * 4U] << 24) | ((uint32_t)p[i * 4U + 1U] << 16) | ((uint32_t)p[i * 4U + 2U] << 8) |
                   ((uint32_t)p[i * 4U + 3U]);
        }
        for (size_t i = 16U; i < 64U; i++) {
            uint32_t s0 = vec_rotr32(w[i - 15U], 7U) ^ vec_rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3U);
            uint32_t s1 = vec_rotr32(w[i - 2U], 17U) ^ vec_rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10U);
            w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
        }
        uint32_t a = h[0], b0 = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (size_t i = 0; i < 64U; i++) {
            uint32_t S1 = vec_rotr32(e, 6U) ^ vec_rotr32(e, 11U) ^ vec_rotr32(e, 25U);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t t1 = hh + S1 + ch + k_vec_sha256_k[i] + w[i];
            uint32_t S0 = vec_rotr32(a, 2U) ^ vec_rotr32(a, 13U) ^ vec_rotr32(a, 22U);
            uint32_t maj = (a & b0) ^ (a & c) ^ (b0 & c);
            uint32_t t2 = S0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b0;
            b0 = a;
            a = t1 + t2;
        }
        h[0] += a;
        h[1] += b0;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }
    for (size_t i = 0; i < 8U; i++) {
        digest[i * 4U] = (uint8_t)(h[i] >> 24);
        digest[i * 4U + 1U] = (uint8_t)(h[i] >> 16);
        digest[i * 4U + 2U] = (uint8_t)(h[i] >> 8);
        digest[i * 4U + 3U] = (uint8_t)(h[i]);
    }
    return true;
}

static cJSON *load_vector_json(const char *filename)
{
    char path[512];
    int n = snprintf(path, sizeof(path), "%s/%s", DKS_VECTORS_DIR, filename);
    TEST_ASSERT_TRUE(n > 0 && (size_t)n < sizeof(path));

    FILE *fp = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(fp, path);

    TEST_ASSERT_EQUAL_INT(0, fseek(fp, 0, SEEK_END));
    long sz = ftell(fp);
    if (sz <= 0 || sz >= 1048576L) {
        fclose(fp);
        TEST_FAIL_MESSAGE("invalid vector file size");
        return NULL;
    }
    size_t len = (size_t)sz;
    TEST_ASSERT_EQUAL_INT(0, fseek(fp, 0, SEEK_SET));

    char *buf = (char *)calloc(len + 1U, 1U);
    if (buf == NULL) {
        fclose(fp);
        TEST_FAIL_MESSAGE("out of memory reading vector file");
        return NULL;
    }
    size_t rd = fread(buf, 1U, len, fp);
    fclose(fp);
    TEST_ASSERT_EQUAL_UINT(len, rd);

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    TEST_ASSERT_NOT_NULL_MESSAGE(root, filename);
    return root;
}

static int hex_nibble(char ch)
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    if (ch >= 'a' && ch <= 'f')
        return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F')
        return ch - 'A' + 10;
    return -1;
}

static void parse_hex_bytes(const char *hex, uint8_t *out, size_t nbytes)
{
    TEST_ASSERT_NOT_NULL(hex);
    TEST_ASSERT_EQUAL_UINT(nbytes * 2U, strlen(hex));
    for (size_t i = 0; i < nbytes; i++) {
        int hi = hex_nibble(hex[i * 2U]);
        int lo = hex_nibble(hex[i * 2U + 1U]);
        TEST_ASSERT_TRUE(hi >= 0 && lo >= 0);
        out[i] = (uint8_t)((hi << 4) | lo);
    }
}

static void test_vectors_protocol_json(void)
{
    cJSON *root = load_vector_json("protocol.json");

    /* URL host/normalization vectors */
    const cJSON *urls = cJSON_GetObjectItemCaseSensitive(root, "urls");
    TEST_ASSERT_NOT_NULL(urls);

    const cJSON *valid_urls = cJSON_GetObjectItemCaseSensitive(urls, "valid");
    TEST_ASSERT_TRUE(cJSON_IsArray(valid_urls) && cJSON_GetArraySize(valid_urls) > 0);
    const cJSON *u = NULL;
    cJSON_ArrayForEach(u, valid_urls)
    {
        const char *url = cJSON_GetObjectItemCaseSensitive(u, "url")->valuestring;
        const char *signed_host = cJSON_GetObjectItemCaseSensitive(u, "signedHost")->valuestring;
        int port = cJSON_GetObjectItemCaseSensitive(u, "port")->valueint;

        TEST_ASSERT_TRUE_MESSAGE(dks_url_is_valid_wss(url), url);
        dks_wss_url_t parsed;
        TEST_ASSERT_TRUE_MESSAGE(dks_url_parse_wss(url, &parsed), url);
        TEST_ASSERT_EQUAL_UINT16((uint16_t)port, parsed.port);

        char got_host[144];
        TEST_ASSERT_TRUE_MESSAGE(dks_url_signed_host(url, got_host, sizeof(got_host)), url);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(signed_host, got_host, url);
    }

    const cJSON *rejected_urls = cJSON_GetObjectItemCaseSensitive(urls, "rejected");
    TEST_ASSERT_TRUE(cJSON_IsArray(rejected_urls) && cJSON_GetArraySize(rejected_urls) > 0);
    cJSON_ArrayForEach(u, rejected_urls)
    {
        TEST_ASSERT_TRUE(cJSON_IsString(u));
        TEST_ASSERT_FALSE_MESSAGE(dks_url_is_valid_wss(u->valuestring), u->valuestring);
    }

    /* Session ID and written vectors */
    const cJSON *sessions = cJSON_GetObjectItemCaseSensitive(root, "sessions");
    TEST_ASSERT_NOT_NULL(sessions);

    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(sessions, "valid"))
    {
        uint32_t sid = 0;
        const cJSON *id_item = cJSON_GetObjectItemCaseSensitive(item, "id");
        TEST_ASSERT_TRUE(dks_proto_parse_session_id(id_item, &sid));
        TEST_ASSERT_EQUAL_UINT32((uint32_t)id_item->valuedouble, sid);
    }

    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(sessions, "rejected"))
    {
        const cJSON *state_item = cJSON_GetObjectItemCaseSensitive(item, "state");
        if (cJSON_IsString(state_item) &&
            (strcmp(state_item->valuestring, "open") == 0 || strcmp(state_item->valuestring, "closed") == 0)) {
            uint32_t sid = 0;
            TEST_ASSERT_FALSE(dks_proto_parse_session_id(cJSON_GetObjectItemCaseSensitive(item, "id"), &sid));
        }
    }

    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(sessions, "validAcks"))
    {
        uint32_t sid = 0;
        const cJSON *id_item = cJSON_GetObjectItemCaseSensitive(item, "id");
        TEST_ASSERT_TRUE(dks_proto_parse_session_id(id_item, &sid));
        TEST_ASSERT_EQUAL_UINT32((uint32_t)id_item->valuedouble, sid);
    }

    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(sessions, "rejectedAcks"))
    {
        const cJSON *state_item = cJSON_GetObjectItemCaseSensitive(item, "state");
        if (cJSON_IsString(state_item) &&
            (strcmp(state_item->valuestring, "open") == 0 || strcmp(state_item->valuestring, "closed") == 0 ||
             strcmp(state_item->valuestring, "busy") == 0)) {
            uint32_t sid = 0;
            TEST_ASSERT_FALSE(dks_proto_parse_session_id(cJSON_GetObjectItemCaseSensitive(item, "id"), &sid));
        }
    }

    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(sessions, "validCredits"))
    {
        uint32_t sid = 0, w = 0;
        const cJSON *id_item = cJSON_GetObjectItemCaseSensitive(item, "id");
        const cJSON *w_item = cJSON_GetObjectItemCaseSensitive(item, "written");
        TEST_ASSERT_TRUE(dks_proto_parse_session_id(id_item, &sid));
        TEST_ASSERT_TRUE(dks_proto_parse_u32(w_item, &w));
        TEST_ASSERT_EQUAL_UINT32((uint32_t)id_item->valuedouble, sid);
        TEST_ASSERT_EQUAL_UINT32((uint32_t)w_item->valuedouble, w);
    }

    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(sessions, "rejectedCredits"))
    {
        uint32_t sid = 0, w = 0;
        bool ok_id = dks_proto_parse_session_id(cJSON_GetObjectItemCaseSensitive(item, "id"), &sid);
        bool ok_w = dks_proto_parse_u32(cJSON_GetObjectItemCaseSensitive(item, "written"), &w);
        TEST_ASSERT_FALSE(ok_id && ok_w);
    }

    cJSON_Delete(root);
}

static void test_vectors_claim_code_json(void)
{
    cJSON *root = load_vector_json("claim_code.json");
    const char *device_id = cJSON_GetObjectItemCaseSensitive(root, "deviceId")->valuestring;
    TEST_ASSERT_NOT_NULL(device_id);

    const cJSON *cases = cJSON_GetObjectItemCaseSensitive(root, "cases");
    TEST_ASSERT_TRUE(cJSON_IsArray(cases) && cJSON_GetArraySize(cases) > 0);
    const cJSON *c = NULL;
    cJSON_ArrayForEach(c, cases)
    {
        const char *bytes_hex = cJSON_GetObjectItemCaseSensitive(c, "bytesHex")->valuestring;
        const char *expected_code = cJSON_GetObjectItemCaseSensitive(c, "claimCode")->valuestring;
        const char *expected_hash = cJSON_GetObjectItemCaseSensitive(c, "claimCodeHash")->valuestring;

        uint8_t raw[5];
        parse_hex_bytes(bytes_hex, raw, sizeof(raw));

        char code[DKS_CLAIM_CODE_BUF_SIZE];
        TEST_ASSERT_TRUE(dks_claim_code_encode(raw, code));
        TEST_ASSERT_EQUAL_STRING(expected_code, code);
        TEST_ASSERT_TRUE(dks_claim_code_is_valid(code));

        char hash[DKS_CLAIM_HASH_BUF_SIZE];
        TEST_ASSERT_TRUE(dks_claim_code_hash(device_id, code, vec_sha256, NULL, hash));
        TEST_ASSERT_EQUAL_STRING(expected_hash, hash);
    }

    /* Negative unhyphenated check */
    const cJSON *neg = cJSON_GetObjectItemCaseSensitive(root, "negativeUnhyphenated");
    TEST_ASSERT_NOT_NULL(neg);
    const char *canon = cJSON_GetObjectItemCaseSensitive(neg, "canonicalClaimCode")->valuestring;
    const char *canon_hash = cJSON_GetObjectItemCaseSensitive(neg, "canonicalHash")->valuestring;
    const char *unhyph = cJSON_GetObjectItemCaseSensitive(neg, "unhyphenatedClaimCode")->valuestring;
    const char *unhyph_hash = cJSON_GetObjectItemCaseSensitive(neg, "unhyphenatedHash")->valuestring;

    char hash[DKS_CLAIM_HASH_BUF_SIZE];
    TEST_ASSERT_TRUE(dks_claim_code_hash(device_id, canon, vec_sha256, NULL, hash));
    TEST_ASSERT_EQUAL_STRING(canon_hash, hash);
    TEST_ASSERT_FALSE(dks_claim_code_is_valid(unhyph));
    TEST_ASSERT_FALSE(dks_claim_code_hash(device_id, unhyph, vec_sha256, NULL, hash));
    TEST_ASSERT_TRUE(strcmp(canon_hash, unhyph_hash) != 0);

    /* Invalid format vectors */
    const cJSON *invalid = cJSON_GetObjectItemCaseSensitive(root, "invalidFormats");
    TEST_ASSERT_TRUE(cJSON_IsArray(invalid) && cJSON_GetArraySize(invalid) > 0);
    const cJSON *inv = NULL;
    cJSON_ArrayForEach(inv, invalid)
    {
        TEST_ASSERT_TRUE(cJSON_IsString(inv));
        TEST_ASSERT_FALSE_MESSAGE(dks_claim_code_is_valid(inv->valuestring), inv->valuestring);
        TEST_ASSERT_FALSE_MESSAGE(dks_claim_code_hash(device_id, inv->valuestring, vec_sha256, NULL, hash),
                                  inv->valuestring);
    }

    cJSON_Delete(root);
}

void register_vectors_tests(void)
{
    RUN_TEST(test_vectors_protocol_json);
    RUN_TEST(test_vectors_claim_code_json);
}

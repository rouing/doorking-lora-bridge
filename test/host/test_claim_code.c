#include "dks_claim_code.h"
#include "unity.h"

#include <string.h>

/* Test-only minimal FIPS 180-2 SHA-256 reference implementation */
static const uint32_t k_sha256_k[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

static uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32U - n)); }

static bool ref_sha256(void *ctx, const uint8_t *data, size_t len, uint8_t digest[32])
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
            uint32_t s0 = rotr32(w[i - 15U], 7U) ^ rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3U);
            uint32_t s1 = rotr32(w[i - 2U], 17U) ^ rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10U);
            w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
        }
        uint32_t a = h[0], b0 = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (size_t i = 0; i < 64U; i++) {
            uint32_t S1 = rotr32(e, 6U) ^ rotr32(e, 11U) ^ rotr32(e, 25U);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t t1 = hh + S1 + ch + k_sha256_k[i] + w[i];
            uint32_t S0 = rotr32(a, 2U) ^ rotr32(a, 13U) ^ rotr32(a, 22U);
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

static void test_claim_code_encode_and_hash_vectors(void)
{
    uint8_t digest[32];
    TEST_ASSERT_TRUE(ref_sha256(NULL, (const uint8_t *)"abc", 3U, digest));
    static const uint8_t k_abc_sha256[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };
    TEST_ASSERT_EQUAL_UINT8_ARRAY(k_abc_sha256, digest, 32U);

    char code[DKS_CLAIM_CODE_BUF_SIZE];
    const uint8_t r0[5] = {0x00, 0x00, 0x00, 0x00, 0x00};
    TEST_ASSERT_TRUE(dks_claim_code_encode(r0, code));
    TEST_ASSERT_EQUAL_STRING("0000-0000", code);

    const uint8_t rmax[5] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    TEST_ASSERT_TRUE(dks_claim_code_encode(rmax, code));
    TEST_ASSERT_EQUAL_STRING("ZZZZ-ZZZZ", code);

    const uint8_t rvec[5] = {0x01, 0x23, 0x45, 0x67, 0x89};
    TEST_ASSERT_TRUE(dks_claim_code_encode(rvec, code));
    TEST_ASSERT_TRUE(dks_claim_code_is_valid(code));

    /* Unhyphenated or ambiguous letters I/L/O/U must be rejected */
    TEST_ASSERT_FALSE(dks_claim_code_is_valid("00000000"));
    TEST_ASSERT_FALSE(dks_claim_code_is_valid("000I-0000"));
    TEST_ASSERT_FALSE(dks_claim_code_is_valid("000L-0000"));
    TEST_ASSERT_FALSE(dks_claim_code_is_valid("000O-0000"));
    TEST_ASSERT_FALSE(dks_claim_code_is_valid("000U-0000"));

    char hex[DKS_CLAIM_HASH_BUF_SIZE];
    TEST_ASSERT_TRUE(dks_claim_code_hash("0123456789abcdef", "0000-0000", ref_sha256, NULL, hex));
    TEST_ASSERT_EQUAL_UINT(64U, strlen(hex));

    /* Unhyphenated form is rejected by dks_claim_code_hash */
    TEST_ASSERT_FALSE(dks_claim_code_hash("0123456789abcdef", "00000000", ref_sha256, NULL, hex));

    dks_claim_code_zeroize(code, sizeof(code));
    for (size_t i = 0; i < sizeof(code); i++) {
        TEST_ASSERT_EQUAL_UINT8(0, (uint8_t)code[i]);
    }
}

static void test_claim_code_rtc_record(void)
{
    dks_claim_rtc_record_t rec;
    char out[DKS_CLAIM_CODE_BUF_SIZE];

    TEST_ASSERT_TRUE(dks_claim_rtc_encode("7K3M-9P2Q", &rec));
    TEST_ASSERT_TRUE(dks_claim_rtc_decode(&rec, out));
    TEST_ASSERT_EQUAL_STRING("7K3M-9P2Q", out);

    /* Bit flip must fail CRC */
    rec.code[0] ^= 0x01;
    TEST_ASSERT_FALSE(dks_claim_rtc_decode(&rec, out));

    TEST_ASSERT_TRUE(dks_claim_rtc_encode("7K3M-9P2Q", &rec));
    dks_claim_rtc_clear(&rec);
    TEST_ASSERT_FALSE(dks_claim_rtc_decode(&rec, out));
}

void register_claim_code_tests(void)
{
    RUN_TEST(test_claim_code_encode_and_hash_vectors);
    RUN_TEST(test_claim_code_rtc_record);
}

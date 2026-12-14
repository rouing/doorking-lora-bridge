#include "dks_claim_code.h"

#include <stdio.h>
#include <string.h>

static const char k_crockford[33] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

static bool is_crockford_upper(char c)
{
    for (size_t i = 0; i < 32U; i++) {
        if (k_crockford[i] == c) {
            return true;
        }
    }
    return false;
}

static uint32_t crc32_ieee(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (crc & 1U) ? 0xEDB88320U : 0U;
            crc = (crc >> 1U) ^ mask;
        }
    }
    return ~crc;
}

bool dks_claim_code_encode(const uint8_t rand5[5], char out[DKS_CLAIM_CODE_BUF_SIZE])
{
    if (!rand5 || !out) {
        return false;
    }

    uint64_t val = ((uint64_t)rand5[0] << 32) |
                   ((uint64_t)rand5[1] << 24) |
                   ((uint64_t)rand5[2] << 16) |
                   ((uint64_t)rand5[3] << 8) |
                   ((uint64_t)rand5[4]);

    for (size_t i = 0; i < 4U; i++) {
        unsigned idx = (unsigned)((val >> (35U - 5U * i)) & 0x1FU);
        out[i] = k_crockford[idx];
    }
    out[4] = '-';
    for (size_t i = 4U; i < 8U; i++) {
        unsigned idx = (unsigned)((val >> (35U - 5U * i)) & 0x1FU);
        out[i + 1U] = k_crockford[idx];
    }
    out[9] = '\0';
    return true;
}

bool dks_claim_code_is_valid(const char *code)
{
    if (!code) {
        return false;
    }
    if (strlen(code) != DKS_CLAIM_CODE_LEN || code[4] != '-') {
        return false;
    }
    for (size_t i = 0; i < DKS_CLAIM_CODE_LEN; i++) {
        if (i == 4U) {
            continue;
        }
        if (!is_crockford_upper(code[i])) {
            return false;
        }
    }
    return true;
}

bool dks_claim_code_hash(const char *device_id,
                         const char *claim_code,
                         dks_sha256_fn sha256_fn,
                         void *sha_ctx,
                         char hex_out[DKS_CLAIM_HASH_BUF_SIZE])
{
    if (!device_id || !claim_code || !sha256_fn || !hex_out) {
        return false;
    }
    if (strlen(device_id) != 16U || !dks_claim_code_is_valid(claim_code)) {
        return false;
    }

    char msg[64];
    int n = snprintf(msg, sizeof(msg), "dks-claim-v1\n%s\n%s", device_id, claim_code);
    if (n <= 0 || (size_t)n >= sizeof(msg)) {
        return false;
    }

    uint8_t digest[32];
    if (!sha256_fn(sha_ctx, (const uint8_t *)msg, (size_t)n, digest)) {
        return false;
    }

    static const char k_hex[] = "0123456789abcdef";
    for (size_t i = 0; i < 32U; i++) {
        hex_out[i * 2U] = k_hex[(digest[i] >> 4U) & 0x0FU];
        hex_out[i * 2U + 1U] = k_hex[digest[i] & 0x0FU];
    }
    hex_out[64] = '\0';
    return true;
}

void dks_claim_code_zeroize(void *buf, size_t len)
{
    if (!buf || len == 0) {
        return;
    }
    volatile uint8_t *p = (volatile uint8_t *)buf;
    while (len--) {
        *p++ = 0;
    }
}

bool dks_claim_rtc_encode(const char claim_code[DKS_CLAIM_CODE_BUF_SIZE],
                          dks_claim_rtc_record_t *out_rec)
{
    if (!claim_code || !out_rec || !dks_claim_code_is_valid(claim_code)) {
        return false;
    }
    memset(out_rec, 0, sizeof(*out_rec));
    out_rec->magic = DKS_CLAIM_RTC_MAGIC;
    memcpy(out_rec->code, claim_code, DKS_CLAIM_CODE_BUF_SIZE);
    out_rec->crc32 = crc32_ieee((const uint8_t *)out_rec,
                                offsetof(dks_claim_rtc_record_t, crc32));
    return true;
}

bool dks_claim_rtc_decode(const dks_claim_rtc_record_t *rec,
                          char out_code[DKS_CLAIM_CODE_BUF_SIZE])
{
    if (!rec || !out_code) {
        return false;
    }
    if (rec->magic != DKS_CLAIM_RTC_MAGIC) {
        return false;
    }
    uint32_t expected_crc = crc32_ieee((const uint8_t *)rec,
                                       offsetof(dks_claim_rtc_record_t, crc32));
    if (rec->crc32 != expected_crc) {
        return false;
    }
    if (rec->code[DKS_CLAIM_CODE_LEN] != '\0' || !dks_claim_code_is_valid(rec->code)) {
        return false;
    }
    memcpy(out_code, rec->code, DKS_CLAIM_CODE_BUF_SIZE);
    return true;
}

void dks_claim_rtc_clear(dks_claim_rtc_record_t *rec)
{
    if (!rec) {
        return;
    }
    dks_claim_code_zeroize(rec, sizeof(*rec));
}

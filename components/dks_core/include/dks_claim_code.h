#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_CLAIM_CODE_LEN       9U  /* "XXXX-XXXX" */
#define DKS_CLAIM_CODE_BUF_SIZE  10U /* "XXXX-XXXX\0" */
#define DKS_CLAIM_HASH_HEX_LEN   64U
#define DKS_CLAIM_HASH_BUF_SIZE  65U
#define DKS_CLAIM_RTC_MAGIC      0x444B4331U /* "DKC1" */

typedef bool (*dks_sha256_fn)(void *ctx, const uint8_t *data, size_t len, uint8_t digest[32]);

typedef struct {
    uint32_t magic;
    char code[DKS_CLAIM_CODE_BUF_SIZE];
    uint8_t reserved[2];
    uint32_t crc32;
} dks_claim_rtc_record_t;
#ifndef __cplusplus
_Static_assert(sizeof(dks_claim_rtc_record_t) == 20U, "dks_claim_rtc_record_t RTC layout changed");
#endif

/* Encode 5 CSPRNG bytes (40 bits) into canonical uppercase "XXXX-XXXX" Crockford Base32. */
bool dks_claim_code_encode(const uint8_t rand5[5], char out[DKS_CLAIM_CODE_BUF_SIZE]);

/* Validate canonical uppercase "XXXX-XXXX" Crockford Base32 string. */
bool dks_claim_code_is_valid(const char *code);

/*
 * Compute sha256("dks-claim-v1\n" + device_id + "\n" + claim_code) as 64 lowercase hex chars.
 * claim_code must be the canonical 9-byte hyphenated "XXXX-XXXX" form.
 */
bool dks_claim_code_hash(const char *device_id,
                         const char *claim_code,
                         dks_sha256_fn sha256_fn,
                         void *sha_ctx,
                         char hex_out[DKS_CLAIM_HASH_BUF_SIZE]);

/* Volatile zeroize for RAM claim code buffers. */
void dks_claim_code_zeroize(void *buf, size_t len);

/* Encode/decode RTC_NOINIT_ATTR record with magic + IEEE CRC32. */
bool dks_claim_rtc_encode(const char claim_code[DKS_CLAIM_CODE_BUF_SIZE],
                          dks_claim_rtc_record_t *out_rec);
bool dks_claim_rtc_decode(const dks_claim_rtc_record_t *rec,
                          char out_code[DKS_CLAIM_CODE_BUF_SIZE]);
void dks_claim_rtc_clear(dks_claim_rtc_record_t *rec);

#ifdef __cplusplus
}
#endif

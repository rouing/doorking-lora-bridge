#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_BACKOFF_RTC_MAGIC          0x444B4231U /* "DKB1" */
#define DKS_BACKOFF_PERSIST_MIN_WAIT_S 1800U       /* 30 min */
#define DKS_BACKOFF_PERSIST_MAX_BTN_S  120U        /* 120 s */

typedef struct {
    uint32_t magic;
    uint32_t server_url_hash;
    uint32_t wait_remaining_s;
    uint32_t pending_btn_remaining_s;
    uint32_t crc32;
} dks_backoff_rtc_record_t;
#ifndef __cplusplus
_Static_assert(sizeof(dks_backoff_rtc_record_t) == 20U, "dks_backoff_rtc_record_t RTC layout changed");
#endif

/**
 * 32-bit FNV-1a hash of serverUrl (0 if url is NULL).
 */
uint32_t dks_backoff_persist_url_hash(const char *url);

/**
 * Decide at wait start whether a backoff wait should be persisted across reboots.
 * Returns true iff mandated && total_wait_s >= 1800 s.
 */
bool dks_backoff_should_persist(uint32_t total_wait_s, bool mandated);

/**
 * Encode RTC_NOINIT_ATTR backoff record with magic + IEEE CRC32.
 * Stores wait_remaining_s as given (caller passes 0 for non-persisted waits).
 * pending_btn_remaining_s is clamped to <= 120 s.
 */
bool dks_backoff_persist_encode(uint32_t server_url_hash,
                                uint32_t wait_remaining_s,
                                uint32_t pending_btn_remaining_s,
                                dks_backoff_rtc_record_t *out_rec);

/**
 * Decode and validate RTC_NOINIT_ATTR backoff record.
 * Returns false if magic/CRC is invalid or server_url_hash does not match expected_url_hash.
 * Returns any decoded wait_remaining_s as stored; pending_btn_remaining_s is clamped to <= 120 s.
 */
bool dks_backoff_persist_decode(const dks_backoff_rtc_record_t *rec,
                                uint32_t expected_url_hash,
                                uint32_t *wait_remaining_s_out,
                                uint32_t *pending_btn_remaining_s_out);

/**
 * Zeroize RTC backoff record.
 */
void dks_backoff_persist_clear(dks_backoff_rtc_record_t *rec);

#ifdef __cplusplus
}
#endif

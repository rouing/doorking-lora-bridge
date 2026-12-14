#include "dks_backoff_persist.h"

#include <stddef.h>
#include <string.h>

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

uint32_t dks_backoff_persist_url_hash(const char *url)
{
    if (!url) {
        return 0U;
    }
    uint32_t hash = 2166136261U;
    for (const unsigned char *p = (const unsigned char *)url; *p != '\0'; p++) {
        hash ^= (uint32_t)(*p);
        hash *= 16777619U;
    }
    return hash;
}

bool dks_backoff_should_persist(uint32_t total_wait_s, bool mandated)
{
    return mandated && (total_wait_s >= DKS_BACKOFF_PERSIST_MIN_WAIT_S);
}

bool dks_backoff_persist_encode(uint32_t server_url_hash,
                                uint32_t wait_remaining_s,
                                uint32_t pending_btn_remaining_s,
                                dks_backoff_rtc_record_t *out_rec)
{
    if (!out_rec) {
        return false;
    }

    uint32_t wait_s = wait_remaining_s;
    uint32_t btn_s = (pending_btn_remaining_s > DKS_BACKOFF_PERSIST_MAX_BTN_S)
                         ? DKS_BACKOFF_PERSIST_MAX_BTN_S
                         : pending_btn_remaining_s;

    memset(out_rec, 0, sizeof(*out_rec));
    out_rec->magic = DKS_BACKOFF_RTC_MAGIC;
    out_rec->server_url_hash = server_url_hash;
    out_rec->wait_remaining_s = wait_s;
    out_rec->pending_btn_remaining_s = btn_s;
    out_rec->crc32 = crc32_ieee((const uint8_t *)out_rec, offsetof(dks_backoff_rtc_record_t, crc32));
    return true;
}

bool dks_backoff_persist_decode(const dks_backoff_rtc_record_t *rec,
                                uint32_t expected_url_hash,
                                uint32_t *wait_remaining_s_out,
                                uint32_t *pending_btn_remaining_s_out)
{
    if (wait_remaining_s_out) {
        *wait_remaining_s_out = 0U;
    }
    if (pending_btn_remaining_s_out) {
        *pending_btn_remaining_s_out = 0U;
    }
    if (!rec || rec->magic != DKS_BACKOFF_RTC_MAGIC) {
        return false;
    }

    uint32_t calc = crc32_ieee((const uint8_t *)rec, offsetof(dks_backoff_rtc_record_t, crc32));
    if (calc != rec->crc32) {
        return false;
    }

    if (rec->server_url_hash != expected_url_hash) {
        return false;
    }

    uint32_t wait_s = rec->wait_remaining_s;
    uint32_t btn_s = (rec->pending_btn_remaining_s > DKS_BACKOFF_PERSIST_MAX_BTN_S)
                         ? DKS_BACKOFF_PERSIST_MAX_BTN_S
                         : rec->pending_btn_remaining_s;

    if (wait_remaining_s_out) {
        *wait_remaining_s_out = wait_s;
    }
    if (pending_btn_remaining_s_out) {
        *pending_btn_remaining_s_out = btn_s;
    }
    return true;
}

void dks_backoff_persist_clear(dks_backoff_rtc_record_t *rec)
{
    if (rec) {
        memset(rec, 0, sizeof(*rec));
    }
}

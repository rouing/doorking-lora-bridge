#include "dks_radio_state.h"
#include "dks_crc32.h"
#include <stddef.h>

void dks_radio_rtc_clear(dks_radio_rtc_record_t *rec)
{
    if (rec == NULL) {
        return;
    }
    dks_radio_rtc_encode(rec, DKS_RADIO_OK, false, false);
}

void dks_radio_rtc_encode(
    dks_radio_rtc_record_t *rec,
    dks_radio_state_t state,
    bool rct_in_progress,
    bool update_mode_marked)
{
    if (rec == NULL) {
        return;
    }
    uint8_t persisted_state = (state == DKS_RADIO_OK) ? (uint8_t)DKS_RADIO_OK : (uint8_t)DKS_RADIO_UNKNOWN;
    rec->magic = DKS_RADIO_RTC_MAGIC;
    rec->radio_state = persisted_state;
    rec->rct_in_progress = rct_in_progress ? 1U : 0U;
    rec->update_mode_marked = update_mode_marked ? 1U : 0U;
    rec->reserved = 0U;
    rec->crc32 = dks_crc32_ieee((const uint8_t *)rec, offsetof(dks_radio_rtc_record_t, crc32));
}

bool dks_radio_rtc_decode(
    const dks_radio_rtc_record_t *rec,
    bool is_power_on_reset,
    dks_radio_state_t *state_out,
    bool *update_mode_out)
{
    if (is_power_on_reset) {
        if (state_out != NULL) {
            *state_out = DKS_RADIO_OK;
        }
        if (update_mode_out != NULL) {
            *update_mode_out = false;
        }
        return true;
    }

    if (rec == NULL || rec->magic != DKS_RADIO_RTC_MAGIC) {
        if (state_out != NULL) {
            *state_out = DKS_RADIO_UNKNOWN;
        }
        if (update_mode_out != NULL) {
            *update_mode_out = false;
        }
        return false;
    }

    uint32_t expected_crc = dks_crc32_ieee((const uint8_t *)rec, offsetof(dks_radio_rtc_record_t, crc32));
    if (rec->crc32 != expected_crc ||
        rec->rct_in_progress > 1U ||
        rec->update_mode_marked > 1U ||
        (rec->radio_state != (uint8_t)DKS_RADIO_OK && rec->radio_state != (uint8_t)DKS_RADIO_UNKNOWN)) {
        if (state_out != NULL) {
            *state_out = DKS_RADIO_UNKNOWN;
        }
        if (update_mode_out != NULL) {
            *update_mode_out = false;
        }
        return false;
    }

    bool um = (rec->update_mode_marked != 0U);
    if (update_mode_out != NULL) {
        *update_mode_out = um;
    }

    if (rec->rct_in_progress != 0U) {
        if (state_out != NULL) {
            *state_out = DKS_RADIO_UNKNOWN;
        }
        return false;
    }

    if (state_out != NULL) {
        *state_out = (dks_radio_state_t)rec->radio_state;
    }
    return true;
}

const char *dks_radio_state_str(dks_radio_state_t state)
{
    switch (state) {
        case DKS_RADIO_OK:
            return "ok";
        case DKS_RADIO_BUSY:
            return "busy";
        case DKS_RADIO_UNKNOWN:
        default:
            return "unknown";
    }
}

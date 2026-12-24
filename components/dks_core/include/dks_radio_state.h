#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_RADIO_RTC_MAGIC 0x444B5253U /* "DKRS" */

typedef enum {
    DKS_RADIO_OK = 0,
    DKS_RADIO_BUSY,
    DKS_RADIO_UNKNOWN,
} dks_radio_state_t;

typedef struct {
    uint32_t magic;
    uint8_t radio_state;
    uint8_t rct_in_progress;
    uint8_t update_mode_marked;
    uint8_t reserved;
    uint32_t crc32;
} dks_radio_rtc_record_t;

/**
 * Initialize a clean RTC record (OK, not in progress, not in update mode) with valid CRC32.
 */
void dks_radio_rtc_clear(dks_radio_rtc_record_t *rec);

/**
 * Encode radio state, rct_in_progress, and update_mode_marked into an RTC record with IEEE CRC32.
 */
void dks_radio_rtc_encode(dks_radio_rtc_record_t *rec, dks_radio_state_t state, bool rct_in_progress,
                          bool update_mode_marked);

/**
 * Decode an RTC record at boot.
 * - On power-on reset: sets *state_out = DKS_RADIO_OK, *update_mode_out = false, returns true.
 * - On non-power-on reset:
 *   - If magic/CRC invalid or rct_in_progress is set: sets *state_out = DKS_RADIO_UNKNOWN,
 *     returns false (preserving update_mode_marked if CRC was valid).
 *   - Otherwise restores radio_state and update_mode_marked and returns true.
 */
bool dks_radio_rtc_decode(const dks_radio_rtc_record_t *rec, bool is_power_on_reset, dks_radio_state_t *state_out,
                          bool *update_mode_out);

/**
 * Returns "ok", "busy", or "unknown".
 */
const char *dks_radio_state_str(dks_radio_state_t state);

#ifdef __cplusplus
}
#endif

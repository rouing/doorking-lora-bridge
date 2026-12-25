#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_E220_READ_REQ_LEN 3U
#define DKS_E220_READ_REPLY_LEN 14U
#define DKS_E220_WRITE_REQ_LEN 11U
#define DKS_E220_WRITE_REPLY_LEN 11U
#define DKS_E220_STR_MAX 32U

typedef struct {
    uint16_t address;
    uint8_t baud_idx;        /* 0..7: 1200 .. 115200 */
    uint8_t parity_idx;      /* 0..3 */
    uint8_t air_rate_idx;    /* 0..7 */
    uint8_t packet_size_idx; /* 0..3: 200/128/64/32 B */
    bool channel_rssi;
    uint8_t power_idx; /* 0..3 */
    uint8_t channel;
    bool rssi_byte;
    bool fixed_mode;
    bool lbt;
    bool wor_tx;
    uint8_t wor_cycle_idx; /* 0..7: 500 .. 4000 ms */
    uint16_t key;          /* write-only secret: never log or return */
    uint8_t ver_major;
    uint8_t ver_minor;
    uint8_t band_code; /* raw ENC byte: 10 = 400/470 MHz, 11 = 900/915 MHz */
    uint8_t cap_dbm;
    char fw_code[DKS_E220_STR_MAX];
    char dev_type[DKS_E220_STR_MAX];
} dks_e220_cfg_t;

/* Validates the C1 00 0B header and unpacks bytes 3..13. Fields not in the frame are zeroed. */
bool dks_e220_decode_read_reply(const uint8_t buf[14], dks_e220_cfg_t *out);

/* Builds C0 00 08 ADDRH ADDRL SP1 SP2 CH OPT KEYH KEYL; out-of-range fields are clamped. */
void dks_e220_encode_write_req(const dks_e220_cfg_t *cfg, uint8_t out[11]);

/* True when clamped writable fields match between want and readback (key and identity fields ignored). */
bool dks_e220_cfg_matches_written(const dks_e220_cfg_t *want, const dks_e220_cfg_t *readback);

/* True when buf starts with C1 00 08. */
bool dks_e220_validate_write_reply(const uint8_t buf[11]);

/* Channel frequency in kHz. dev_type (e.g. "E220-230T22S") wins over band_code when it names a band. */
uint32_t dks_e220_freq_khz(uint8_t band_code, const char *dev_type, uint8_t channel);

/* 19200 8N1, 19.2 Kbps air, 200 B packets, max power, no RSSI bytes, transparent mode. */
void dks_e220_apply_doorking_preset(dks_e220_cfg_t *cfg);

#ifdef __cplusplus
}
#endif

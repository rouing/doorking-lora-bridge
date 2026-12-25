#include "dks_e220.h"

#include <string.h>

static uint8_t clamp_u8(uint8_t v, uint8_t max) { return (v > max) ? max : v; }

bool dks_e220_decode_read_reply(const uint8_t buf[14], dks_e220_cfg_t *out)
{
    if (buf == NULL || out == NULL) {
        return false;
    }
    if (buf[0] != 0xC1U || buf[1] != 0x00U || buf[2] != 0x0BU) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->address = (uint16_t)(((uint16_t)buf[3] << 8) | buf[4]);

    uint8_t sp1 = buf[5];
    out->baud_idx = (uint8_t)(sp1 >> 5);
    out->parity_idx = (uint8_t)((sp1 >> 3) & 0x03U);
    out->air_rate_idx = (uint8_t)(sp1 & 0x07U);

    uint8_t sp2 = buf[6];
    out->packet_size_idx = (uint8_t)(sp2 >> 6);
    out->channel_rssi = ((sp2 >> 5) & 0x01U) != 0U;
    out->power_idx = (uint8_t)(sp2 & 0x03U);

    out->channel = buf[7];

    uint8_t opt = buf[8];
    out->rssi_byte = (opt & 0x80U) != 0U;
    out->fixed_mode = (opt & 0x40U) != 0U;
    out->lbt = (opt & 0x10U) != 0U;
    out->wor_tx = (opt & 0x08U) != 0U;
    out->wor_cycle_idx = (uint8_t)(opt & 0x07U);

    out->key = (uint16_t)(((uint16_t)buf[9] << 8) | buf[10]);
    out->ver_major = (uint8_t)(buf[11] >> 4);
    out->ver_minor = (uint8_t)(buf[11] & 0x0FU);
    out->band_code = buf[12];
    out->cap_dbm = buf[13];
    return true;
}

static void encode_writable_regs(const dks_e220_cfg_t *cfg, uint8_t regs[6])
{
    regs[0] = (uint8_t)(cfg->address >> 8);
    regs[1] = (uint8_t)(cfg->address & 0xFFU);
    regs[2] = (uint8_t)((clamp_u8(cfg->baud_idx, 7U) << 5) | (clamp_u8(cfg->parity_idx, 3U) << 3) |
                        clamp_u8(cfg->air_rate_idx, 7U));
    regs[3] = (uint8_t)((clamp_u8(cfg->packet_size_idx, 3U) << 6) | ((cfg->channel_rssi ? 1U : 0U) << 5) |
                        clamp_u8(cfg->power_idx, 3U));
    regs[4] = cfg->channel;
    regs[5] =
        (uint8_t)(((cfg->rssi_byte ? 1U : 0U) << 7) | ((cfg->fixed_mode ? 1U : 0U) << 6) | ((cfg->lbt ? 1U : 0U) << 4) |
                  ((cfg->wor_tx ? 1U : 0U) << 3) | clamp_u8(cfg->wor_cycle_idx, 7U));
}

void dks_e220_encode_write_req(const dks_e220_cfg_t *cfg, uint8_t out[11])
{
    if (cfg == NULL || out == NULL) {
        return;
    }
    out[0] = 0xC0U;
    out[1] = 0x00U;
    out[2] = 0x08U;
    encode_writable_regs(cfg, &out[3]);
    out[9] = (uint8_t)(cfg->key >> 8);
    out[10] = (uint8_t)(cfg->key & 0xFFU);
}

bool dks_e220_cfg_matches_written(const dks_e220_cfg_t *want, const dks_e220_cfg_t *readback)
{
    if (want == NULL || readback == NULL) {
        return false;
    }
    uint8_t want_regs[6];
    uint8_t rb_regs[6];
    encode_writable_regs(want, want_regs);
    encode_writable_regs(readback, rb_regs);
    return memcmp(want_regs, rb_regs, sizeof(want_regs)) == 0;
}

bool dks_e220_validate_write_reply(const uint8_t buf[11])
{
    return buf != NULL && buf[0] == 0xC1U && buf[1] == 0x00U && buf[2] == 0x08U;
}

uint32_t dks_e220_freq_khz(uint8_t band_code, const char *dev_type, uint8_t channel)
{
    int band = 400;
    if (band_code == 11U) {
        band = 900;
    }
    if (dev_type != NULL) {
        if (strstr(dev_type, "230") != NULL) {
            band = 230;
        } else if (strstr(dev_type, "900") != NULL) {
            band = 900;
        } else if (strstr(dev_type, "400") != NULL) {
            band = 400;
        }
    }

    switch (band) {
    case 230:
        return 220125U + (uint32_t)channel * 250U;
    case 900:
        return 850125U + (uint32_t)channel * 1000U;
    default:
        return 410125U + (uint32_t)channel * 1000U;
    }
}

void dks_e220_apply_doorking_preset(dks_e220_cfg_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    cfg->baud_idx = 4U;
    cfg->parity_idx = 0U;
    cfg->air_rate_idx = 5U;
    cfg->packet_size_idx = 0U;
    cfg->power_idx = 0U;
    cfg->rssi_byte = false;
    cfg->fixed_mode = false;
    cfg->channel_rssi = false;
}

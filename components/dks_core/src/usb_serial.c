#include "dks_usb_serial.h"

const dks_usb_allow_entry_t *dks_usb_allowlist_match(const dks_usb_allow_entry_t *entries,
                                                     size_t count,
                                                     uint16_t vid,
                                                     uint16_t pid)
{
    if (entries == NULL || count == 0) {
        return NULL;
    }

    for (size_t i = 0; i < count; i++) {
        if (entries[i].vid == vid && entries[i].pid == pid) {
            return &entries[i];
        }
    }

    return NULL;
}

uint16_t dks_cp210x_encode_line_ctl(uint8_t data_bits, uint8_t parity, uint8_t stop_bits)
{
    uint16_t bits_field = (data_bits >= 5U && data_bits <= 8U) ? (uint16_t)data_bits : 8U;
    uint16_t parity_field = (parity <= 4U) ? (uint16_t)parity : 0U;
    uint16_t stop_field = (stop_bits <= 2U) ? (uint16_t)stop_bits : 0U;

    return (uint16_t)((bits_field << 8) | (parity_field << 4) | stop_field);
}

void dks_cp210x_encode_baud_le(uint32_t baud, uint8_t out[4])
{
    if (out == NULL) {
        return;
    }

    out[0] = (uint8_t)(baud & 0xFFU);
    out[1] = (uint8_t)((baud >> 8) & 0xFFU);
    out[2] = (uint8_t)((baud >> 16) & 0xFFU);
    out[3] = (uint8_t)((baud >> 24) & 0xFFU);
}

uint16_t dks_cp210x_encode_mhs(bool dtr, bool rts)
{
    uint16_t val = 0x0300U; /* DTR write mask (0x0100) | RTS write mask (0x0200) */
    if (dtr) {
        val |= 0x0001U;
    }
    if (rts) {
        val |= 0x0002U;
    }
    return val;
}

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DKS_USB_DRV_NONE = 0,
    DKS_USB_DRV_CDC_ACM = 1,
    DKS_USB_DRV_CP210X = 2,
} dks_usb_drv_t;

typedef struct {
    uint16_t vid;
    uint16_t pid;
    dks_usb_drv_t drv;
    const char *name;
} dks_usb_allow_entry_t;

#define DKS_CP210X_REQ_TYPE_OUT     0x41U
#define DKS_CP210X_REQ_IFC_ENABLE   0x00U
#define DKS_CP210X_REQ_SET_LINE_CTL 0x03U
#define DKS_CP210X_REQ_SET_MHS      0x07U
#define DKS_CP210X_REQ_SET_BAUDRATE 0x1EU

const dks_usb_allow_entry_t *dks_usb_allowlist_match(const dks_usb_allow_entry_t *entries,
                                                     size_t count,
                                                     uint16_t vid,
                                                     uint16_t pid);

uint16_t dks_cp210x_encode_line_ctl(uint8_t data_bits, uint8_t parity, uint8_t stop_bits);
void dks_cp210x_encode_baud_le(uint32_t baud, uint8_t out[4]);
uint16_t dks_cp210x_encode_mhs(bool dtr, bool rts);

#ifdef __cplusplus
}
#endif

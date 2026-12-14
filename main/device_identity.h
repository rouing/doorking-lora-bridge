#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DEVICE_ID_NVS_NAMESPACE   "bridge_id"
#define DEVICE_ID_HEX_LEN         16
#define DEVICE_PUBKEY_SPKI_B64_MAX 132

typedef enum {
    DEVICE_ID_REASON_LOADED = 0,
    DEVICE_ID_REASON_GENERATED_FIRST_BOOT,
    DEVICE_ID_REASON_REGENERATED_CORRUPT,
    DEVICE_ID_REASON_GENERATED_NVS_ERASED,
    DEVICE_ID_REASON_EFUSE_HARDWARE,
} device_identity_init_reason_t;

/* Initialize (or generate on first boot) the persistent ECDSA P-256 device identity. */
esp_err_t device_identity_init(void);

/* Note that NVS was erased earlier during this boot (called by dks_nvs_init()). */
void device_identity_note_nvs_erased(void);

/* Reason recorded by device_identity_init(). */
device_identity_init_reason_t device_identity_get_init_reason(void);
const char *device_identity_get_init_reason_str(void);

/* 16-char lowercase hex device ID: first 8 bytes of SHA-256(SPKI DER). */
const char *device_identity_get_id(void);

/* Key source: "ecdsa_efuse" (hardware eFuse key) or "nvs_sw" (software key in NVS). */
const char *device_identity_get_key_source(void);

/* Standard Base64-encoded 91-byte X.509 SPKI DER public key (~124 chars). */
const char *device_identity_get_spki_b64(void);
const char *device_identity_get_pubkey_spki_b64(void);

/* Last 4 uppercase hex characters of device_id (for BLE name DKS-Bridge-XXXX). */
void device_identity_get_short_suffix(char out[5]);

/* Sign msg with SHA-256 + ECDSA P-256; writes ASN.1 DER signature (up to 72 bytes). */
esp_err_t device_identity_sign_ecdsa_der(const uint8_t *msg, size_t msg_len,
                                         uint8_t *der_out, size_t der_cap,
                                         size_t *der_len_out);

/* Explicit factory key wipe (NOT called by 5 s BOOT press / config_store_reset). */
esp_err_t device_identity_wipe_for_factory_key_reset(void);

#ifdef __cplusplus
}
#endif

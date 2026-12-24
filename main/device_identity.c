#include "device_identity.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "esp_efuse.h"
#include "esp_efuse_chip.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/base64.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/psa_util.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "psa_crypto_driver_esp_ecdsa.h"

static const char *TAG = "device_identity";

#define NVS_KEY_PRIV_D   "priv_d"
#define P256_SCALAR_LEN  32
#define P256_SEC1_LEN    65
#define P256_SPKI_LEN    91
#define P256_RAW_SIG_LEN 64

/* ASN.1 DER SubjectPublicKeyInfo header for P-256 uncompressed EC public key (26 bytes). */
static const uint8_t k_p256_spki_prefix[26] = {
    0x30, 0x59,
    0x30, 0x13,
    0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01,
    0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07,
    0x03, 0x42, 0x00,
};

static SemaphoreHandle_t s_id_mutex = NULL;
static bool s_initialized = false;
static bool s_hw_ecdsa = false;
static bool s_nvs_erased_this_boot = false;
static device_identity_init_reason_t s_init_reason = DEVICE_ID_REASON_LOADED;
static psa_key_id_t s_key_id = 0;
static uint8_t s_pub_sec1[P256_SEC1_LEN];
static uint8_t s_pub_spki_der[P256_SPKI_LEN];
static char s_pub_spki_b64[DEVICE_PUBKEY_SPKI_B64_MAX];
static char s_device_id[DEVICE_ID_HEX_LEN + 1];

static void ensure_mutex(void)
{
    if (s_id_mutex == NULL) {
        s_id_mutex = xSemaphoreCreateMutex();
        configASSERT(s_id_mutex != NULL);
    }
}

static esp_err_t derive_public_artifacts_from_key(psa_key_id_t key_id)
{
    size_t pub_len = 0;
    psa_status_t st = psa_export_public_key(key_id, s_pub_sec1, sizeof(s_pub_sec1), &pub_len);
    if (st != PSA_SUCCESS || pub_len != P256_SEC1_LEN || s_pub_sec1[0] != 0x04U) {
        ESP_LOGE(TAG, "psa_export_public_key failed (st=%d, len=%u)", (int)st, (unsigned)pub_len);
        return ESP_FAIL;
    }

    memcpy(s_pub_spki_der, k_p256_spki_prefix, sizeof(k_p256_spki_prefix));
    memcpy(s_pub_spki_der + sizeof(k_p256_spki_prefix), s_pub_sec1, P256_SEC1_LEN);

    size_t b64_len = 0;
    int ret = mbedtls_base64_encode((unsigned char *)s_pub_spki_b64, sizeof(s_pub_spki_b64),
                                    &b64_len, s_pub_spki_der, sizeof(s_pub_spki_der));
    if (ret != 0 || b64_len >= sizeof(s_pub_spki_b64)) {
        ESP_LOGE(TAG, "SPKI base64 encode failed (-0x%04X)", (unsigned)(-ret));
        return ESP_FAIL;
    }
    s_pub_spki_b64[b64_len] = '\0';

    uint8_t digest[32];
    size_t digest_len = 0;
    st = psa_hash_compute(PSA_ALG_SHA_256,
                          s_pub_spki_der, sizeof(s_pub_spki_der),
                          digest, sizeof(digest), &digest_len);
    if (st != PSA_SUCCESS || digest_len != sizeof(digest)) {
        ESP_LOGE(TAG, "psa_hash_compute(SPKI) failed (st=%d)", (int)st);
        return ESP_FAIL;
    }

    for (size_t i = 0; i < 8; i++) {
        snprintf(s_device_id + (i * 2), 3, "%02x", digest[i]);
    }
    s_device_id[DEVICE_ID_HEX_LEN] = '\0';
    return ESP_OK;
}

static esp_err_t init_hw_ecdsa_key(esp_efuse_block_t efuse_blk)
{
    esp_ecdsa_opaque_key_t opaque_key = {
        .curve = ESP_ECDSA_CURVE_SECP256R1,
        .efuse_block = (uint8_t)efuse_blk,
    };

    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_set_key_lifetime(&attr, PSA_KEY_LIFETIME_ESP_ECDSA_VOLATILE);

    psa_status_t st = psa_import_key(&attr, (const uint8_t *)&opaque_key, sizeof(opaque_key), &s_key_id);
    if (st != PSA_SUCCESS) {
        ESP_LOGE(TAG, "psa_import_key(efuse blk=%d) failed (st=%d)", (int)efuse_blk, (int)st);
        s_key_id = 0;
        return ESP_FAIL;
    }

    esp_err_t err = derive_public_artifacts_from_key(s_key_id);
    if (err != ESP_OK) {
        (void)psa_destroy_key(s_key_id);
        s_key_id = 0;
        return err;
    }

    s_hw_ecdsa = true;
    s_init_reason = DEVICE_ID_REASON_EFUSE_HARDWARE;
    return ESP_OK;
}

static esp_err_t init_sw_nvs_key(void)
{
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));

    uint8_t priv_d[P256_SCALAR_LEN];
    memset(priv_d, 0, sizeof(priv_d));
    bool loaded = false;
    device_identity_init_reason_t reason = DEVICE_ID_REASON_GENERATED_FIRST_BOOT;

    nvs_handle_t h;
    esp_err_t err = nvs_open(DEVICE_ID_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_OK) {
        size_t len = sizeof(priv_d);
        err = nvs_get_blob(h, NVS_KEY_PRIV_D, priv_d, &len);
        nvs_close(h);
        if (err == ESP_OK && len == P256_SCALAR_LEN) {
            psa_status_t st = psa_import_key(&attr, priv_d, sizeof(priv_d), &s_key_id);
            if (st == PSA_SUCCESS && derive_public_artifacts_from_key(s_key_id) == ESP_OK) {
                loaded = true;
                reason = DEVICE_ID_REASON_LOADED;
            } else {
                if (s_key_id != 0) {
                    (void)psa_destroy_key(s_key_id);
                    s_key_id = 0;
                }
                reason = DEVICE_ID_REASON_REGENERATED_CORRUPT;
                ESP_LOGW(TAG, "Stored key invalid; regenerating P-256 identity");
            }
        } else if (err == ESP_OK || err == ESP_ERR_NVS_INVALID_LENGTH) {
            reason = DEVICE_ID_REASON_REGENERATED_CORRUPT;
            ESP_LOGW(TAG, "Stored key malformed in NVS (err=%s, len=%u); regenerating P-256 identity",
                     esp_err_to_name(err), (unsigned)len);
        } else if (err == ESP_ERR_NVS_NOT_FOUND) {
            reason = DEVICE_ID_REASON_GENERATED_NVS_ERASED;
            ESP_LOGI(TAG, "Stored key absent in NVS namespace '%s'; generating P-256 identity",
                     DEVICE_ID_NVS_NAMESPACE);
        } else {
            ESP_LOGE(TAG, "nvs_get_blob(%s/%s) failed: %s",
                     DEVICE_ID_NVS_NAMESPACE, NVS_KEY_PRIV_D, esp_err_to_name(err));
            mbedtls_platform_zeroize(priv_d, sizeof(priv_d));
            return err;
        }
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        reason = s_nvs_erased_this_boot
            ? DEVICE_ID_REASON_GENERATED_NVS_ERASED
            : DEVICE_ID_REASON_GENERATED_FIRST_BOOT;
    } else {
        ESP_LOGE(TAG, "nvs_open(%s, READONLY) failed: %s",
                 DEVICE_ID_NVS_NAMESPACE, esp_err_to_name(err));
        mbedtls_platform_zeroize(priv_d, sizeof(priv_d));
        return err;
    }

    if (!loaded) {
        ESP_LOGI(TAG, "Generating new ECDSA P-256 device identity in NVS '%s'", DEVICE_ID_NVS_NAMESPACE);
        psa_status_t st = psa_generate_key(&attr, &s_key_id);
        if (st != PSA_SUCCESS) {
            ESP_LOGE(TAG, "psa_generate_key failed (st=%d)", (int)st);
            mbedtls_platform_zeroize(priv_d, sizeof(priv_d));
            return ESP_FAIL;
        }

        size_t priv_len = 0;
        st = psa_export_key(s_key_id, priv_d, sizeof(priv_d), &priv_len);
        if (st != PSA_SUCCESS || priv_len != P256_SCALAR_LEN) {
            ESP_LOGE(TAG, "psa_export_key failed (st=%d, len=%u)", (int)st, (unsigned)priv_len);
            (void)psa_destroy_key(s_key_id);
            s_key_id = 0;
            mbedtls_platform_zeroize(priv_d, sizeof(priv_d));
            return ESP_FAIL;
        }

        err = nvs_open(DEVICE_ID_NVS_NAMESPACE, NVS_READWRITE, &h);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "nvs_open(%s) failed: %s", DEVICE_ID_NVS_NAMESPACE, esp_err_to_name(err));
            (void)psa_destroy_key(s_key_id);
            s_key_id = 0;
            mbedtls_platform_zeroize(priv_d, sizeof(priv_d));
            return err;
        }

        err = nvs_set_blob(h, NVS_KEY_PRIV_D, priv_d, P256_SCALAR_LEN);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);

        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed persisting device private key: %s", esp_err_to_name(err));
            (void)psa_destroy_key(s_key_id);
            s_key_id = 0;
            mbedtls_platform_zeroize(priv_d, sizeof(priv_d));
            return err;
        }

        err = derive_public_artifacts_from_key(s_key_id);
        if (err != ESP_OK) {
            (void)psa_destroy_key(s_key_id);
            s_key_id = 0;
            mbedtls_platform_zeroize(priv_d, sizeof(priv_d));
            return err;
        }
    }

    mbedtls_platform_zeroize(priv_d, sizeof(priv_d));
    s_hw_ecdsa = false;
    s_init_reason = reason;
    return ESP_OK;
}

void device_identity_note_nvs_erased(void)
{
    s_nvs_erased_this_boot = true;
}

esp_err_t device_identity_init(void)
{
    ensure_mutex();
    if (xSemaphoreTake(s_id_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
        ESP_LOGE(TAG, "Timed out acquiring device identity mutex");
        return ESP_ERR_TIMEOUT;
    }

    if (s_initialized) {
        xSemaphoreGive(s_id_mutex);
        return ESP_OK;
    }

    psa_status_t st = psa_crypto_init();
    if (st != PSA_SUCCESS) {
        ESP_LOGE(TAG, "psa_crypto_init failed (st=%d)", (int)st);
        xSemaphoreGive(s_id_mutex);
        return ESP_FAIL;
    }

    esp_err_t err = ESP_FAIL;
    esp_efuse_block_t efuse_blk = EFUSE_BLK_MAX;
    if (esp_efuse_find_purpose(ESP_EFUSE_KEY_PURPOSE_ECDSA_KEY_P256, &efuse_blk)) {
        ESP_LOGI(TAG, "Using hardware ECDSA P-256 key in eFuse block %d", (int)efuse_blk);
        err = init_hw_ecdsa_key(efuse_blk);
    } else {
        err = init_sw_nvs_key();
    }

    if (err != ESP_OK) {
        xSemaphoreGive(s_id_mutex);
        return err;
    }

    s_initialized = true;
    xSemaphoreGive(s_id_mutex);

    ESP_LOGI(TAG, "Device identity ready: deviceId=%s keySource=%s reason=%s",
             s_device_id, device_identity_get_key_source(), device_identity_get_init_reason_str());
    return ESP_OK;
}

device_identity_init_reason_t device_identity_get_init_reason(void)
{
    return s_init_reason;
}

const char *device_identity_get_init_reason_str(void)
{
    switch (s_init_reason) {
    case DEVICE_ID_REASON_LOADED:
        return "loaded";
    case DEVICE_ID_REASON_GENERATED_FIRST_BOOT:
        return "generated_first_boot";
    case DEVICE_ID_REASON_REGENERATED_CORRUPT:
        return "regenerated_corrupt";
    case DEVICE_ID_REASON_GENERATED_NVS_ERASED:
        return "generated_nvs_erased";
    case DEVICE_ID_REASON_EFUSE_HARDWARE:
        return "efuse_hardware";
    default:
        return "unknown";
    }
}

const char *device_identity_get_id(void)
{
    return s_initialized ? s_device_id : "";
}

const char *device_identity_get_key_source(void)
{
    return s_hw_ecdsa ? "ecdsa_efuse" : "nvs_sw";
}

const char *device_identity_get_spki_b64(void)
{
    return s_initialized ? s_pub_spki_b64 : "";
}

const char *device_identity_get_pubkey_spki_b64(void)
{
    return device_identity_get_spki_b64();
}

void device_identity_get_short_suffix(char out[5])
{
    if (!out) {
        return;
    }
    if (!s_initialized || strlen(s_device_id) < 4) {
        memcpy(out, "0000", 5);
        return;
    }
    const char *tail = s_device_id + (DEVICE_ID_HEX_LEN - 4);
    for (int i = 0; i < 4; i++) {
        out[i] = (char)toupper((unsigned char)tail[i]);
    }
    out[4] = '\0';
}

esp_err_t device_identity_sign_ecdsa_der(const uint8_t *msg, size_t msg_len,
                                         uint8_t *der_out, size_t der_cap,
                                         size_t *der_len_out)
{
    if (!msg || !der_out || !der_len_out || der_cap == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    *der_len_out = 0;

    ensure_mutex();
    if (xSemaphoreTake(s_id_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
        ESP_LOGE(TAG, "Timed out acquiring device identity mutex");
        return ESP_ERR_TIMEOUT;
    }
    if (!s_initialized || s_key_id == 0) {
        xSemaphoreGive(s_id_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t hash[32];
    uint8_t raw_sig[P256_RAW_SIG_LEN];
    size_t hash_len = 0;
    size_t raw_len = 0;
    esp_err_t res = ESP_FAIL;

    psa_status_t st = psa_hash_compute(PSA_ALG_SHA_256, msg, msg_len,
                                       hash, sizeof(hash), &hash_len);
    if (st != PSA_SUCCESS || hash_len != sizeof(hash)) {
        ESP_LOGE(TAG, "psa_hash_compute failed (st=%d)", (int)st);
        goto cleanup;
    }

    st = psa_sign_hash(s_key_id, PSA_ALG_ECDSA(PSA_ALG_SHA_256),
                       hash, hash_len,
                       raw_sig, sizeof(raw_sig), &raw_len);
    if (st != PSA_SUCCESS || raw_len != P256_RAW_SIG_LEN) {
        ESP_LOGE(TAG, "psa_sign_hash failed (st=%d, len=%u)", (int)st, (unsigned)raw_len);
        goto cleanup;
    }

    size_t slen = 0;
    int ret = mbedtls_ecdsa_raw_to_der(256, raw_sig, raw_len, der_out, der_cap, &slen);
    if (ret != 0) {
        ESP_LOGE(TAG, "mbedtls_ecdsa_raw_to_der failed (-0x%04X)", (unsigned)(-ret));
        goto cleanup;
    }

    *der_len_out = slen;
    res = ESP_OK;

cleanup:
    mbedtls_platform_zeroize(raw_sig, sizeof(raw_sig));
    mbedtls_platform_zeroize(hash, sizeof(hash));
    xSemaphoreGive(s_id_mutex);
    return res;
}

esp_err_t device_identity_wipe_for_factory_key_reset(void)
{
    ensure_mutex();
    if (xSemaphoreTake(s_id_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
        ESP_LOGE(TAG, "Timed out acquiring device identity mutex");
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t err = ESP_OK;
    if (!s_hw_ecdsa) {
        nvs_handle_t h;
        err = nvs_open(DEVICE_ID_NVS_NAMESPACE, NVS_READWRITE, &h);
        if (err == ESP_OK) {
            err = nvs_erase_all(h);
            if (err == ESP_OK) {
                err = nvs_commit(h);
            }
            nvs_close(h);
        } else if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
    }

    if (s_key_id != 0) {
        (void)psa_destroy_key(s_key_id);
        s_key_id = 0;
    }
    memset(s_pub_sec1, 0, sizeof(s_pub_sec1));
    memset(s_pub_spki_der, 0, sizeof(s_pub_spki_der));
    memset(s_pub_spki_b64, 0, sizeof(s_pub_spki_b64));
    memset(s_device_id, 0, sizeof(s_device_id));
    s_initialized = false;

    xSemaphoreGive(s_id_mutex);
    return err;
}

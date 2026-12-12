#include "device_identity.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/base64.h"
#include "mbedtls/bignum.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/ecp.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"
#include "nvs.h"

static const char *TAG = "device_identity";

#define NVS_KEY_PRIV_D   "priv_d"
#define P256_SCALAR_LEN  32
#define P256_SEC1_LEN    65
#define P256_SPKI_LEN    91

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
static uint8_t s_priv_d[P256_SCALAR_LEN];
static uint8_t s_pub_sec1[P256_SEC1_LEN];
static uint8_t s_pub_spki_der[P256_SPKI_LEN];
static char s_pub_spki_b64[DEVICE_PUBKEY_SPKI_B64_MAX];
static char s_device_id[DEVICE_ID_HEX_LEN + 1];

static int esp_hw_rng_cb(void *p_rng, unsigned char *output, size_t output_len)
{
    (void)p_rng;
    if (output && output_len > 0) {
        esp_fill_random(output, output_len);
    }
    return 0;
}

static void ensure_mutex(void)
{
    if (s_id_mutex == NULL) {
        s_id_mutex = xSemaphoreCreateMutex();
    }
}

static esp_err_t derive_public_artifacts(const uint8_t priv_d[P256_SCALAR_LEN])
{
    mbedtls_ecp_group grp;
    mbedtls_mpi d;
    mbedtls_ecp_point Q;

    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&Q);

    esp_err_t res = ESP_FAIL;
    int ret = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1);
    if (ret != 0) {
        ESP_LOGE(TAG, "mbedtls_ecp_group_load failed (-0x%04X)", (unsigned)(-ret));
        goto cleanup;
    }

    ret = mbedtls_mpi_read_binary(&d, priv_d, P256_SCALAR_LEN);
    if (ret != 0) {
        ESP_LOGE(TAG, "mbedtls_mpi_read_binary failed (-0x%04X)", (unsigned)(-ret));
        goto cleanup;
    }

    ret = mbedtls_ecp_check_privkey(&grp, &d);
    if (ret != 0) {
        ESP_LOGE(TAG, "Invalid P-256 private scalar (-0x%04X)", (unsigned)(-ret));
        goto cleanup;
    }

    ret = mbedtls_ecp_mul(&grp, &Q, &d, &grp.G, esp_hw_rng_cb, NULL);
    if (ret != 0) {
        ESP_LOGE(TAG, "mbedtls_ecp_mul failed (-0x%04X)", (unsigned)(-ret));
        goto cleanup;
    }

    size_t olen = 0;
    ret = mbedtls_ecp_point_write_binary(&grp, &Q, MBEDTLS_ECP_PF_UNCOMPRESSED,
                                         &olen, s_pub_sec1, sizeof(s_pub_sec1));
    if (ret != 0 || olen != P256_SEC1_LEN) {
        ESP_LOGE(TAG, "mbedtls_ecp_point_write_binary failed (-0x%04X, len=%u)",
                 (unsigned)(-ret), (unsigned)olen);
        goto cleanup;
    }

    memcpy(s_pub_spki_der, k_p256_spki_prefix, sizeof(k_p256_spki_prefix));
    memcpy(s_pub_spki_der + sizeof(k_p256_spki_prefix), s_pub_sec1, P256_SEC1_LEN);

    size_t b64_len = 0;
    ret = mbedtls_base64_encode((unsigned char *)s_pub_spki_b64, sizeof(s_pub_spki_b64),
                                &b64_len, s_pub_spki_der, sizeof(s_pub_spki_der));
    if (ret != 0 || b64_len >= sizeof(s_pub_spki_b64)) {
        ESP_LOGE(TAG, "SPKI base64 encode failed (-0x%04X)", (unsigned)(-ret));
        goto cleanup;
    }
    s_pub_spki_b64[b64_len] = '\0';

    uint8_t digest[32];
    ret = mbedtls_sha256(s_pub_spki_der, sizeof(s_pub_spki_der), digest, 0);
    if (ret != 0) {
        ESP_LOGE(TAG, "SHA-256 failed (-0x%04X)", (unsigned)(-ret));
        goto cleanup;
    }

    for (size_t i = 0; i < 8; i++) {
        snprintf(s_device_id + (i * 2), 3, "%02x", digest[i]);
    }
    s_device_id[DEVICE_ID_HEX_LEN] = '\0';
    res = ESP_OK;

cleanup:
    mbedtls_ecp_point_free(&Q);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    return res;
}

static esp_err_t generate_and_store_keypair(uint8_t priv_d_out[P256_SCALAR_LEN])
{
    mbedtls_ecdsa_context ctx;
    mbedtls_mpi d;
    mbedtls_ecdsa_init(&ctx);
    mbedtls_mpi_init(&d);

    esp_err_t res = ESP_FAIL;
    int ret = mbedtls_ecdsa_genkey(&ctx, MBEDTLS_ECP_DP_SECP256R1, esp_hw_rng_cb, NULL);
    if (ret != 0) {
        ESP_LOGE(TAG, "mbedtls_ecdsa_genkey failed (-0x%04X)", (unsigned)(-ret));
        goto cleanup;
    }

    ret = mbedtls_ecp_export(&ctx, NULL, &d, NULL);
    if (ret != 0) {
        ESP_LOGE(TAG, "mbedtls_ecp_export failed (-0x%04X)", (unsigned)(-ret));
        goto cleanup;
    }

    ret = mbedtls_mpi_write_binary(&d, priv_d_out, P256_SCALAR_LEN);
    if (ret != 0) {
        ESP_LOGE(TAG, "mbedtls_mpi_write_binary failed (-0x%04X)", (unsigned)(-ret));
        goto cleanup;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(DEVICE_ID_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(%s) failed: %s", DEVICE_ID_NVS_NAMESPACE, esp_err_to_name(err));
        res = err;
        goto cleanup;
    }

    err = nvs_set_blob(h, NVS_KEY_PRIV_D, priv_d_out, P256_SCALAR_LEN);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed persisting device private key: %s", esp_err_to_name(err));
        res = err;
        goto cleanup;
    }

    res = ESP_OK;

cleanup:
    mbedtls_mpi_free(&d);
    mbedtls_ecdsa_free(&ctx);
    return res;
}

esp_err_t device_identity_init(void)
{
    ensure_mutex();
    xSemaphoreTake(s_id_mutex, portMAX_DELAY);

    if (s_initialized) {
        xSemaphoreGive(s_id_mutex);
        return ESP_OK;
    }

    bool loaded = false;
    uint8_t priv_d[P256_SCALAR_LEN];
    memset(priv_d, 0, sizeof(priv_d));

    nvs_handle_t h;
    esp_err_t err = nvs_open(DEVICE_ID_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_OK) {
        size_t len = sizeof(priv_d);
        err = nvs_get_blob(h, NVS_KEY_PRIV_D, priv_d, &len);
        nvs_close(h);
        if (err == ESP_OK && len == P256_SCALAR_LEN) {
            if (derive_public_artifacts(priv_d) == ESP_OK) {
                loaded = true;
            } else {
                ESP_LOGW(TAG, "Stored key invalid; regenerating P-256 identity");
            }
        }
    }

    if (!loaded) {
        ESP_LOGI(TAG, "Generating new ECDSA P-256 device identity in NVS '%s'", DEVICE_ID_NVS_NAMESPACE);
        err = generate_and_store_keypair(priv_d);
        if (err != ESP_OK) {
            mbedtls_platform_zeroize(priv_d, sizeof(priv_d));
            xSemaphoreGive(s_id_mutex);
            return err;
        }
        err = derive_public_artifacts(priv_d);
        if (err != ESP_OK) {
            mbedtls_platform_zeroize(priv_d, sizeof(priv_d));
            xSemaphoreGive(s_id_mutex);
            return err;
        }
    }

    memcpy(s_priv_d, priv_d, P256_SCALAR_LEN);
    mbedtls_platform_zeroize(priv_d, sizeof(priv_d));
    s_initialized = true;

    xSemaphoreGive(s_id_mutex);

    ESP_LOGI(TAG, "Device identity ready: deviceId=%s", s_device_id);
    return ESP_OK;
}

const char *device_identity_get_id(void)
{
    return s_initialized ? s_device_id : "";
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
        strcpy(out, "0000");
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
    xSemaphoreTake(s_id_mutex, portMAX_DELAY);
    if (!s_initialized) {
        xSemaphoreGive(s_id_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t hash[32];
    int ret = mbedtls_sha256(msg, msg_len, hash, 0);
    if (ret != 0) {
        xSemaphoreGive(s_id_mutex);
        return ESP_FAIL;
    }

    mbedtls_ecdsa_context ctx;
    mbedtls_ecdsa_init(&ctx);

    esp_err_t res = ESP_FAIL;
    ret = mbedtls_ecp_read_key(MBEDTLS_ECP_DP_SECP256R1, &ctx, s_priv_d, P256_SCALAR_LEN);
    if (ret != 0) {
        ESP_LOGE(TAG, "mbedtls_ecp_read_key failed (-0x%04X)", (unsigned)(-ret));
        goto cleanup;
    }

    size_t slen = 0;
    ret = mbedtls_ecdsa_write_signature(&ctx, MBEDTLS_MD_SHA256,
                                        hash, sizeof(hash),
                                        der_out, der_cap, &slen,
                                        esp_hw_rng_cb, NULL);
    if (ret != 0) {
        ESP_LOGE(TAG, "mbedtls_ecdsa_write_signature failed (-0x%04X)", (unsigned)(-ret));
        goto cleanup;
    }

    *der_len_out = slen;
    res = ESP_OK;

cleanup:
    mbedtls_ecdsa_free(&ctx);
    mbedtls_platform_zeroize(hash, sizeof(hash));
    xSemaphoreGive(s_id_mutex);
    return res;
}

esp_err_t device_identity_wipe_for_factory_key_reset(void)
{
    ensure_mutex();
    xSemaphoreTake(s_id_mutex, portMAX_DELAY);

    nvs_handle_t h;
    esp_err_t err = nvs_open(DEVICE_ID_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_erase_all(h);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }

    mbedtls_platform_zeroize(s_priv_d, sizeof(s_priv_d));
    memset(s_pub_sec1, 0, sizeof(s_pub_sec1));
    memset(s_pub_spki_der, 0, sizeof(s_pub_spki_der));
    memset(s_pub_spki_b64, 0, sizeof(s_pub_spki_b64));
    memset(s_device_id, 0, sizeof(s_device_id));
    s_initialized = false;

    xSemaphoreGive(s_id_mutex);
    ESP_LOGW(TAG, "Device identity keypair wiped from NVS '%s'", DEVICE_ID_NVS_NAMESPACE);
    return err;
}

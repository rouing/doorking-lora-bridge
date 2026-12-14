#include "wifi_eap.h"

#if CONFIG_DKS_ENABLE_WIRELESS

#include <string.h>
#include "esp_eap_client.h"
#include "esp_log.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"

static const char *TAG = "wifi_eap";

#define NVS_KEY_EN     "en"
#define NVS_KEY_METHOD "method"
#define NVS_KEY_ID     "id"
#define NVS_KEY_USER   "user"
#define NVS_KEY_PASS   "pass"

static bool is_valid_method(wifi_eap_method_t method)
{
    return method == WIFI_EAP_METHOD_NONE ||
           method == WIFI_EAP_METHOD_PEAP ||
           method == WIFI_EAP_METHOD_TTLS;
}

static esp_err_t read_nvs_str(nvs_handle_t h, const char *key, char *dst, size_t dst_size)
{
    size_t required = dst_size;
    esp_err_t err = nvs_get_str(h, key, dst, &required);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        dst[0] = '\0';
        return ESP_OK;
    }
    return err;
}

static bool s_eap_active = false;

static void clear_eap_client_creds(void)
{
    esp_eap_client_clear_identity();
    esp_eap_client_clear_username();
    esp_eap_client_clear_password();
    esp_eap_client_clear_ca_cert();
    esp_eap_client_clear_certificate_and_key();
}

esp_err_t wifi_eap_load(wifi_eap_config_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }

    mbedtls_platform_zeroize(out, sizeof(*out));

    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(WIFI_EAP_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(RO) failed: %s", esp_err_to_name(err));
        return err;
    }

    uint8_t en_u8 = 0;
    err = nvs_get_u8(h, NVS_KEY_EN, &en_u8);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        en_u8 = 0;
        err = ESP_OK;
    }
    if (err != ESP_OK) {
        goto fail;
    }
    out->enabled = (en_u8 != 0U);

    uint8_t method_u8 = 0;
    err = nvs_get_u8(h, NVS_KEY_METHOD, &method_u8);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        method_u8 = (uint8_t)WIFI_EAP_METHOD_NONE;
        err = ESP_OK;
    }
    if (err != ESP_OK) {
        goto fail;
    }
    out->method = is_valid_method((wifi_eap_method_t)method_u8)
                      ? (wifi_eap_method_t)method_u8
                      : WIFI_EAP_METHOD_NONE;

    err = read_nvs_str(h, NVS_KEY_ID, out->identity, sizeof(out->identity));
    if (err != ESP_OK) {
        goto fail;
    }

    err = read_nvs_str(h, NVS_KEY_USER, out->username, sizeof(out->username));
    if (err != ESP_OK) {
        goto fail;
    }

    err = read_nvs_str(h, NVS_KEY_PASS, out->password, sizeof(out->password));
    if (err != ESP_OK) {
        goto fail;
    }

    nvs_close(h);
    return ESP_OK;

fail:
    nvs_close(h);
    mbedtls_platform_zeroize(out, sizeof(*out));
    ESP_LOGE(TAG, "nvs read failed: %s", esp_err_to_name(err));
    return err;
}

esp_err_t wifi_eap_save(const wifi_eap_config_t *cfg)
{
    if (!cfg || !is_valid_method(cfg->method)) {
        return ESP_ERR_INVALID_ARG;
    }

    if (strnlen(cfg->identity, sizeof(cfg->identity)) >= sizeof(cfg->identity) ||
        strnlen(cfg->username, sizeof(cfg->username)) >= sizeof(cfg->username) ||
        strnlen(cfg->password, sizeof(cfg->password)) >= sizeof(cfg->password)) {
        return ESP_ERR_INVALID_ARG;
    }

    if (cfg->enabled) {
        if (cfg->method == WIFI_EAP_METHOD_NONE ||
            cfg->username[0] == '\0' ||
            cfg->password[0] == '\0') {
            return ESP_ERR_INVALID_ARG;
        }
    }

    wifi_eap_config_t clean;
    mbedtls_platform_zeroize(&clean, sizeof(clean));
    clean.enabled = cfg->enabled;
    clean.method = cfg->method;
    strlcpy(clean.identity, cfg->identity, sizeof(clean.identity));
    strlcpy(clean.username, cfg->username, sizeof(clean.username));
    strlcpy(clean.password, cfg->password, sizeof(clean.password));

    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(WIFI_EAP_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(RW) failed: %s", esp_err_to_name(err));
        mbedtls_platform_zeroize(&clean, sizeof(clean));
        return err;
    }

    err = nvs_set_u8(h, NVS_KEY_EN, clean.enabled ? 1U : 0U);
    if (err == ESP_OK) {
        err = nvs_set_u8(h, NVS_KEY_METHOD, (uint8_t)clean.method);
    }
    if (err == ESP_OK) {
        err = nvs_set_str(h, NVS_KEY_ID, clean.identity);
    }
    if (err == ESP_OK) {
        err = nvs_set_str(h, NVS_KEY_USER, clean.username);
    }
    if (err == ESP_OK) {
        err = nvs_set_str(h, NVS_KEY_PASS, clean.password);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }

    nvs_close(h);
    mbedtls_platform_zeroize(&clean, sizeof(clean));

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs save failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "Saved EAP config (enabled=%d, method=%u)",
                 cfg->enabled ? 1 : 0, (unsigned)cfg->method);
    }
    return err;
}

esp_err_t wifi_eap_clear(void)
{
    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(WIFI_EAP_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(RW) for clear failed: %s", esp_err_to_name(err));
        return err;
    }

    err = nvs_erase_all(h);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_erase_all failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "Cleared EAP NVS namespace");
    }
    return err;
}

esp_err_t wifi_eap_apply_to_sta(void)
{
    wifi_eap_config_t cfg;
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));

    esp_err_t err = wifi_eap_load(&cfg);
    if (err != ESP_OK) {
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        return err;
    }

    if (!cfg.enabled || cfg.method == WIFI_EAP_METHOD_NONE) {
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        if (s_eap_active) {
            clear_eap_client_creds();
            err = esp_wifi_sta_enterprise_disable();
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "esp_wifi_sta_enterprise_disable failed: %s", esp_err_to_name(err));
            }
            s_eap_active = false;
        }
        return ESP_OK;
    }

    if (cfg.username[0] == '\0' || cfg.password[0] == '\0') {
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        ESP_LOGE(TAG, "EAP enabled but username/password missing");
        return ESP_ERR_INVALID_STATE;
    }

    esp_eap_client_clear_ca_cert();
    esp_eap_client_clear_certificate_and_key();

    if (cfg.identity[0] != '\0') {
        err = esp_eap_client_set_identity((const unsigned char *)cfg.identity,
                                          (int)strlen(cfg.identity));
        if (err != ESP_OK) {
            goto fail;
        }
    } else {
        esp_eap_client_clear_identity();
    }

    err = esp_eap_client_set_username((const unsigned char *)cfg.username,
                                      (int)strlen(cfg.username));
    if (err != ESP_OK) {
        goto fail;
    }

    err = esp_eap_client_set_password((const unsigned char *)cfg.password,
                                      (int)strlen(cfg.password));
    if (err != ESP_OK) {
        goto fail;
    }

    if (cfg.method == WIFI_EAP_METHOD_PEAP) {
        err = esp_eap_client_set_eap_methods(ESP_EAP_TYPE_PEAP);
        if (err != ESP_OK) {
            goto fail;
        }
    } else if (cfg.method == WIFI_EAP_METHOD_TTLS) {
        err = esp_eap_client_set_eap_methods(ESP_EAP_TYPE_TTLS);
        if (err != ESP_OK) {
            goto fail;
        }
        err = esp_eap_client_set_ttls_phase2_method(ESP_EAP_TTLS_PHASE2_MSCHAPV2);
        if (err != ESP_OK) {
            goto fail;
        }
    }

    err = esp_wifi_sta_enterprise_enable();
    if (err != ESP_OK) {
        goto fail;
    }
    s_eap_active = true;

    ESP_LOGI(TAG, "STA Enterprise enabled (method=%u)", (unsigned)cfg.method);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return ESP_OK;

fail:
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    clear_eap_client_creds();
    ESP_LOGE(TAG, "Failed to apply EAP config: %s", esp_err_to_name(err));
    return err;
}

void wifi_eap_get_summary(wifi_eap_summary_t *out)
{
    if (!out) {
        return;
    }

    memset(out, 0, sizeof(*out));

    wifi_eap_config_t cfg;
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));

    if (wifi_eap_load(&cfg) == ESP_OK) {
        out->enabled = cfg.enabled;
        out->method = cfg.method;
        strlcpy(out->identity, cfg.identity, sizeof(out->identity));
        strlcpy(out->username, cfg.username, sizeof(out->username));
        out->pass_set = (cfg.password[0] != '\0');
    }

    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

#endif /* CONFIG_DKS_ENABLE_WIRELESS */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "sdkconfig.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_EAP_NVS_NAMESPACE "bridge_eap"
#define WIFI_EAP_IDENTITY_MAX  64
#define WIFI_EAP_USERNAME_MAX  64
#define WIFI_EAP_PASS_MAX      128

typedef enum {
    WIFI_EAP_METHOD_NONE = 0,
    WIFI_EAP_METHOD_PEAP = 1,
    WIFI_EAP_METHOD_TTLS = 2,
} wifi_eap_method_t;

typedef struct {
    bool enabled;
    wifi_eap_method_t method;
    char identity[WIFI_EAP_IDENTITY_MAX + 1];
    char username[WIFI_EAP_USERNAME_MAX + 1];
    char password[WIFI_EAP_PASS_MAX + 1];
} wifi_eap_config_t;

typedef struct {
    bool enabled;
    wifi_eap_method_t method;
    char identity[WIFI_EAP_IDENTITY_MAX + 1];
    char username[WIFI_EAP_USERNAME_MAX + 1];
    bool pass_set;
} wifi_eap_summary_t;

#ifdef CONFIG_DKS_ENABLE_WIRELESS

esp_err_t wifi_eap_load(wifi_eap_config_t *out);
esp_err_t wifi_eap_save(const wifi_eap_config_t *cfg);
esp_err_t wifi_eap_clear(void);
esp_err_t wifi_eap_apply_to_sta(void);
void wifi_eap_get_summary(wifi_eap_summary_t *out);

#else

static inline esp_err_t wifi_eap_load(wifi_eap_config_t *out)
{
    if (out) {
        memset(out, 0, sizeof(*out));
    }
    return ESP_ERR_NOT_SUPPORTED;
}

static inline esp_err_t wifi_eap_save(const wifi_eap_config_t *cfg)
{
    (void)cfg;
    return ESP_ERR_NOT_SUPPORTED;
}

static inline esp_err_t wifi_eap_clear(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

static inline esp_err_t wifi_eap_apply_to_sta(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

static inline void wifi_eap_get_summary(wifi_eap_summary_t *out)
{
    if (out) {
        memset(out, 0, sizeof(*out));
    }
}

#endif /* CONFIG_DKS_ENABLE_WIRELESS */

#ifdef __cplusplus
}
#endif

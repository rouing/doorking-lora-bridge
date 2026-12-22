#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "sdkconfig.h"
#include "esp_err.h"
#include "esp_netif_types.h"
#include "config_store.h"
#ifdef CONFIG_DKS_ENABLE_WIRELESS
#include "esp_wifi_types.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WIFI_MGR_MODE_OFF = 0,
    WIFI_MGR_MODE_STA,
    WIFI_MGR_MODE_AP,
    WIFI_MGR_MODE_APSTA,
} wifi_mgr_mode_t;

typedef struct {
    wifi_mgr_mode_t mode;
    bool connected;
    char ip_str[16];
    char sta_ssid[33];
    int8_t rssi;
} wifi_status_t;

#ifdef CONFIG_DKS_ENABLE_WIRELESS
esp_err_t wifi_mgr_init(const bridge_config_t *cfg);
void wifi_mgr_get_status(wifi_status_t *out);
esp_err_t wifi_mgr_scan(wifi_ap_record_t *records, uint16_t max_records, uint16_t *found_out);
esp_err_t wifi_mgr_try_join(const char *ssid, const char *pass, uint32_t timeout_ms, const char **reason_out);
void wifi_mgr_restore_from_config(const bridge_config_t *cfg);
void wifi_mgr_apply_dns(const bridge_config_t *cfg);
esp_netif_t *wifi_mgr_get_netif(void);
/* Run deferred STA (re)connects; call from ws_supervisor_task every iteration. */
void wifi_mgr_tick(void);
#else
static inline esp_err_t wifi_mgr_init(const bridge_config_t *cfg)
{
    (void)cfg;
    return ESP_OK;
}

static inline void wifi_mgr_get_status(wifi_status_t *out)
{
    if (out) {
        memset(out, 0, sizeof(*out));
    }
}

static inline void wifi_mgr_apply_dns(const bridge_config_t *cfg)
{
    (void)cfg;
}

static inline void wifi_mgr_restore_from_config(const bridge_config_t *cfg)
{
    (void)cfg;
}

static inline esp_netif_t *wifi_mgr_get_netif(void)
{
    return NULL;
}

static inline void wifi_mgr_tick(void) {}
#endif

#ifdef __cplusplus
}
#endif

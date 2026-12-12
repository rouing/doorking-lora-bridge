#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "config_store.h"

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
    char ap_ip_str[16];
    char ap_ssid[33];
    char sta_ssid[33];
    int8_t rssi;
} wifi_status_t;

esp_err_t wifi_mgr_init(const bridge_config_t *cfg);
void wifi_mgr_get_status(wifi_status_t *out);

#ifdef __cplusplus
}
#endif

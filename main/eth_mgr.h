#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_netif_types.h"
#include "config_store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool initialized;
    bool link_up;
    bool has_ip;
    char ip_str[16];
    char mac_str[18];
    uint16_t speed_mbps;
    bool full_duplex;
} eth_status_t;

esp_err_t eth_mgr_init(const bridge_config_t *cfg);
void eth_mgr_get_status(eth_status_t *out);
/** Set PHY mode live (0=auto 1=100full 2=100half 3=10full 4=10half); restarts the link. */
esp_err_t eth_mgr_set_phy_mode(uint8_t mode);
uint8_t eth_mgr_get_phy_mode(void);
void eth_mgr_apply_dns(const bridge_config_t *cfg);
esp_netif_t *eth_mgr_get_netif(void);

#ifdef __cplusplus
}
#endif

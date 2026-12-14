#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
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

#ifdef __cplusplus
}
#endif

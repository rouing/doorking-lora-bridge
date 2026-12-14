#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "dks_cfg_validate.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CONFIG_NVS_NAMESPACE       "bridge_cfg"
#define CONFIG_DEFAULT_HOSTNAME    "dks-lora-bridge"
#define CONFIG_DEFAULT_DATA_BITS   8
#define CONFIG_DEFAULT_PARITY      0
#define CONFIG_DEFAULT_STOP_BITS   0
#define CONFIG_DEFAULT_ETH_NETMASK "255.255.255.0"
#define CONFIG_SERVER_URL_MAX      192

typedef struct {
    char wifi_ssid[33];
    char wifi_pass[65];
    char hostname[33];
    bool eth_use_static;
    char eth_ip[16];
    char eth_netmask[16];
    char eth_gateway[16];
    char eth_dns[16];
    char server_url[CONFIG_SERVER_URL_MAX];
    uint8_t data_bits;   /* 8 */
    uint8_t parity;      /* 0=None */
    uint8_t stop_bits;   /* 0=1 stop bit (USB CDC bCharFormat) */
    bool configured;     /* explicit NVS flag set by first successful configure */
    bool linked;         /* explicit NVS flag set once registered/linked */
} bridge_config_t;

typedef esp_err_t (*config_store_mutator_t)(bridge_config_t *cfg, void *ctx);

void config_store_defaults(bridge_config_t *cfg);
bool config_store_is_host_allowed(const char *server_url);
bool config_store_validate(const bridge_config_t *cfg);
esp_err_t config_store_load(void);
esp_err_t config_store_save(const bridge_config_t *cfg);
esp_err_t config_store_update(config_store_mutator_t fn, void *ctx);
esp_err_t config_store_set_linked(bool linked);
esp_err_t config_store_reset(void);
void config_store_get(bridge_config_t *out);
int64_t config_store_get_clk_floor(void);
esp_err_t config_store_set_clk_floor(int64_t epoch_s);

#ifdef __cplusplus
}
#endif

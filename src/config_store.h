#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CONFIG_NVS_NAMESPACE       "bridge_cfg"
#define CONFIG_DEFAULT_HOSTNAME    "dks-lora-bridge"
#define CONFIG_DEFAULT_BAUD_RATE   19200
#define CONFIG_DEFAULT_DATA_BITS   8
#define CONFIG_DEFAULT_PARITY      0
#define CONFIG_DEFAULT_STOP_BITS   0
#define CONFIG_DEFAULT_ETH_NETMASK "255.255.255.0"
#define CONFIG_MIN_BAUD_RATE       1200
#define CONFIG_MAX_BAUD_RATE       115200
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
    uint32_t baud_rate;
    uint8_t data_bits;   /* 7 or 8 */
    uint8_t parity;      /* 0=None, 1=Odd, 2=Even */
    uint8_t stop_bits;   /* 0=1 stop bit, 2=2 stop bits (USB CDC bCharFormat) */
    uint16_t usb_vid;    /* 0 = any CDC-ACM device */
    uint16_t usb_pid;    /* 0 = any CDC-ACM device */
} bridge_config_t;

void config_store_defaults(bridge_config_t *cfg);
bool config_store_is_host_allowed(const char *server_url);
bool config_store_is_provisioned(const bridge_config_t *cfg);
bool config_store_validate(const bridge_config_t *cfg);
esp_err_t config_store_load(void);
esp_err_t config_store_save(const bridge_config_t *cfg);
esp_err_t config_store_reset(void);
void config_store_get(bridge_config_t *out);

#ifdef __cplusplus
}
#endif

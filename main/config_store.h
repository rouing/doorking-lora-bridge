#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "dks_cfg_validate.h"
#include "dks_url_host.h"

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
    char mdns_hostname[33];
    bool mdns_enabled;
    bool eth_use_static;
    char eth_ip[16];
    char eth_netmask[16];
    char eth_gateway[16];
    char eth_dns[16];
    char dns_primary[16];
    char dns_backup[16];
    uint8_t eth_phy_mode; /* 0=auto 1=100full 2=100half 3=10full 4=10half */
    bool syslog_enabled;
    char syslog_host[65];
    uint16_t syslog_port;
    bool net_wdt_enabled;
    uint32_t net_wdt_timeout_s;
    char server_host[DKS_URL_AUTHORITY_MAX];
    char ntp_server[65];
    bool ntp_enabled;
    char timezone[65];
    uint8_t data_bits;   /* 8 */
    uint8_t parity;      /* 0=None */
    uint8_t stop_bits;   /* 0=1 stop bit (USB CDC bCharFormat) */
    bool configured;     /* explicit NVS flag set by first successful configure */
    bool linked;         /* explicit NVS flag set once registered/linked */
} bridge_config_t;

typedef esp_err_t (*config_store_mutator_t)(bridge_config_t *cfg, void *ctx);

void config_store_defaults(bridge_config_t *cfg);
bool config_store_is_host_allowed(const char *server_host);
bool config_store_validate(const bridge_config_t *cfg);
esp_err_t config_store_load(void);
esp_err_t config_store_update(config_store_mutator_t fn, void *ctx);
esp_err_t config_store_set_local_user(const char *username,
                                      const uint8_t salt[16],
                                      const uint8_t verifier[384],
                                      uint32_t generation);
bool config_store_is_linked(void);
bool config_store_get_local_user(char *out_username,
                                 size_t user_cap,
                                 uint8_t out_salt[16],
                                 uint8_t out_verifier[384],
                                 uint32_t *out_generation);
uint32_t config_store_get_local_user_gen(void);
esp_err_t config_store_reset(void);
void config_store_get(bridge_config_t *out);
int64_t config_store_get_clk_floor(void);
esp_err_t config_store_set_clk_floor(int64_t epoch_s);

/* 300 s auto-revert trial for remote config_set (RC-7, UD-F5) */
esp_err_t config_store_begin_trial(const bridge_config_t *new_cfg);
esp_err_t config_store_commit_trial(void);
void config_store_poll_commit_retry(void);
esp_err_t config_store_revert_trial_if_due(int64_t uptime_s, bool *out_reverted);
const char *config_store_get_last_change_str(void);

#ifdef __cplusplus
}
#endif

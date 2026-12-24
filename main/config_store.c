#include "config_store.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "sdkconfig.h"
#include "dks_cfg_validate.h"
#include "dks_sec2_session.h"
#include "dks_trial.h"
#include "mbedtls/platform_util.h"
#include "dks_url_host.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "wdt_mutex.h"
#include "esp_timer.h"
#include "nvs.h"
#include "ws_bridge.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "config_store";

static bridge_config_t s_cfg;
static dks_trial_state_t s_trial_state;
static SemaphoreHandle_t s_cfg_mutex = NULL;
static bool s_commit_retry_pending = false;

static bool s_lu_valid = false;
static char s_lu_user[DKS_SEC2_USERNAME_MAX];
static uint8_t s_lu_salt[DKS_SEC2_SALT_LEN];
static uint8_t s_lu_ver[DKS_SEC2_VERIFIER_LEN];
static uint32_t s_lu_gen = 0;

#define CONFIG_PREV_NET_VERSION 2

typedef struct {
    uint8_t version;
    char hostname[33];
    bool eth_use_static;
    char eth_ip[16];
    char eth_netmask[16];
    char eth_gateway[16];
    char eth_dns[16];
    char server_host[DKS_URL_AUTHORITY_MAX];
} config_prev_net_t;

static esp_err_t clear_trial_keys(nvs_handle_t h);

static void ensure_mutex(void)
{
    if (s_cfg_mutex == NULL) {
        s_cfg_mutex = xSemaphoreCreateMutex();
        configASSERT(s_cfg_mutex != NULL);
    }
}

static void fill_default_hostname(char *out, size_t out_size)
{
    uint8_t mac[6] = { 0 };
    if (esp_efuse_mac_get_default(mac) == ESP_OK) {
        snprintf(out, out_size, "doorking-%02x%02x%02x", mac[3], mac[4], mac[5]);
    } else {
        snprintf(out, out_size, "doorking-bridge");
    }
}

static void fill_default_server_host(char out[DKS_URL_AUTHORITY_MAX])
{
    if (dks_url_parse_host(CONFIG_DKS_DEFAULT_SERVER_HOST, NULL)) {
        strlcpy(out, CONFIG_DKS_DEFAULT_SERVER_HOST, DKS_URL_AUTHORITY_MAX);
    }
}

void config_store_defaults(bridge_config_t *cfg)
{
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    fill_default_hostname(cfg->hostname, sizeof(cfg->hostname));
    cfg->mdns_hostname[0] = '\0';
    cfg->mdns_enabled = true;
    cfg->eth_use_static = false;
    cfg->eth_ip[0] = '\0';
    strlcpy(cfg->eth_netmask, CONFIG_DEFAULT_ETH_NETMASK, sizeof(cfg->eth_netmask));
    cfg->eth_gateway[0] = '\0';
    cfg->eth_dns[0] = '\0';
    cfg->dns_primary[0] = '\0';
    cfg->dns_backup[0] = '\0';
    cfg->eth_phy_mode = 0;
    cfg->syslog_enabled = false;
    cfg->syslog_host[0] = '\0';
    cfg->syslog_port = 514;
    cfg->net_wdt_enabled = true;
    cfg->net_wdt_timeout_s = 600;
    fill_default_server_host(cfg->server_host);
    cfg->ntp_server[0] = '\0';
    cfg->ntp_enabled = true;
    strlcpy(cfg->timezone, "UTC0", sizeof(cfg->timezone));
    cfg->data_bits = CONFIG_DEFAULT_DATA_BITS;
    cfg->parity = CONFIG_DEFAULT_PARITY;
    cfg->stop_bits = CONFIG_DEFAULT_STOP_BITS;
    cfg->configured = false;
    cfg->linked = false;
}

bool config_store_is_host_allowed(const char *server_host)
{
    return dks_url_parse_host(server_host, NULL);
}

static bool is_valid_ntp_server(const char *s)
{
    if (!s) {
        return false;
    }
    if (s[0] == '\0') {
        return true;
    }
    size_t len = strnlen(s, 65U);
    if (len == 0U || len > 64U) {
        return false;
    }
    if (s[0] == '-' || s[0] == '.' || s[len - 1U] == '-' || s[len - 1U] == '.') {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') ||
                  (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') ||
                  c == '.' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

static bool is_valid_tz_str(const char *s)
{
    if (!s || s[0] == '\0') {
        return false;
    }
    size_t len = strnlen(s, 65U);
    if (len == 0U || len > 64U) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x21U || c > 0x7EU || c == '/') {
            return false;
        }
    }
    return true;
}

bool config_store_validate(const bridge_config_t *cfg)
{
    if (!cfg) {
        return false;
    }
    const dks_cfg_fields_t fields = {
        .hostname = cfg->hostname,
        .eth_use_static = cfg->eth_use_static,
        .eth_ip = cfg->eth_ip,
        .eth_netmask = cfg->eth_netmask,
        .eth_gateway = cfg->eth_gateway,
        .eth_dns = cfg->eth_dns,
        .server_host = cfg->server_host,
        .baud_rate = DKS_FIXED_BAUD_RATE,
        .data_bits = cfg->data_bits,
        .parity = cfg->parity,
        .stop_bits = cfg->stop_bits,
    };
    if (!dks_cfg_validate(&fields)) {
        return false;
    }
    if (cfg->mdns_hostname[0] != '\0' && !dks_hostname_valid(cfg->mdns_hostname)) {
        return false;
    }
    if (cfg->dns_primary[0] != '\0' && !dks_ipv4_parse(cfg->dns_primary, NULL)) {
        return false;
    }
    if (cfg->dns_backup[0] != '\0' &&
        (cfg->dns_primary[0] == '\0' || !dks_ipv4_parse(cfg->dns_backup, NULL))) {
        return false;
    }
    if (cfg->eth_phy_mode > 4U) {
        return false;
    }
    if (strnlen(cfg->syslog_host, sizeof(cfg->syslog_host)) >= sizeof(cfg->syslog_host) ||
        (cfg->syslog_host[0] != '\0' && !is_valid_ntp_server(cfg->syslog_host))) {
        return false;
    }
    if (cfg->syslog_enabled && (cfg->syslog_host[0] == '\0' || cfg->syslog_port == 0U)) {
        return false;
    }
    if (cfg->net_wdt_timeout_s != 0U && (cfg->net_wdt_timeout_s < 120U || cfg->net_wdt_timeout_s > 3600U)) {
        return false;
    }
    if (!is_valid_ntp_server(cfg->ntp_server)) {
        return false;
    }
    if (!is_valid_tz_str(cfg->timezone)) {
        return false;
    }
    return true;
}

static void read_nvs_str(nvs_handle_t h, const char *key, char *dst, size_t dst_size)
{
    size_t len = dst_size;
    esp_err_t err = nvs_get_str(h, key, dst, &len);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "Failed reading key '%s': %s", key, esp_err_to_name(err));
    }
    dst[dst_size - 1] = '\0';
}

esp_err_t config_store_load(void)
{
    ensure_mutex();

    bridge_config_t loaded;
    config_store_defaults(&loaded);

    nvs_handle_t h;
    esp_err_t err = nvs_open(CONFIG_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "No saved config in NVS; using defaults");
        wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
        s_cfg = loaded;
        xSemaphoreGive(s_cfg_mutex);
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
        wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
        s_cfg = loaded;
        xSemaphoreGive(s_cfg_mutex);
        return err;
    }

    read_nvs_str(h, "wifi_ssid", loaded.wifi_ssid, sizeof(loaded.wifi_ssid));
    read_nvs_str(h, "wifi_pass", loaded.wifi_pass, sizeof(loaded.wifi_pass));
    read_nvs_str(h, "hostname", loaded.hostname, sizeof(loaded.hostname));
    if (loaded.hostname[0] == '\0' || strcmp(loaded.hostname, CONFIG_DEFAULT_HOSTNAME) == 0) {
        fill_default_hostname(loaded.hostname, sizeof(loaded.hostname));
    }
    read_nvs_str(h, "mdns_host", loaded.mdns_hostname, sizeof(loaded.mdns_hostname));
    uint8_t mdns_en = 1;
    if (nvs_get_u8(h, "mdns_en", &mdns_en) == ESP_OK) {
        loaded.mdns_enabled = (mdns_en != 0);
    }

    uint8_t eth_static = 0;
    if (nvs_get_u8(h, "eth_static", &eth_static) == ESP_OK) {
        loaded.eth_use_static = (eth_static != 0);
    }
    read_nvs_str(h, "eth_ip", loaded.eth_ip, sizeof(loaded.eth_ip));
    read_nvs_str(h, "eth_mask", loaded.eth_netmask, sizeof(loaded.eth_netmask));
    read_nvs_str(h, "eth_gw", loaded.eth_gateway, sizeof(loaded.eth_gateway));
    read_nvs_str(h, "eth_dns", loaded.eth_dns, sizeof(loaded.eth_dns));
    read_nvs_str(h, "dns1", loaded.dns_primary, sizeof(loaded.dns_primary));
    read_nvs_str(h, "dns2", loaded.dns_backup, sizeof(loaded.dns_backup));
    {
        uint8_t v8 = 0;
        if (nvs_get_u8(h, "eth_phy", &v8) == ESP_OK && v8 <= 4U) {
            loaded.eth_phy_mode = v8;
        }
        if (nvs_get_u8(h, "sys_en", &v8) == ESP_OK) {
            loaded.syslog_enabled = (v8 != 0);
        }
        read_nvs_str(h, "sys_host", loaded.syslog_host, sizeof(loaded.syslog_host));
        uint16_t v16 = 0;
        if (nvs_get_u16(h, "sys_port", &v16) == ESP_OK && v16 != 0U) {
            loaded.syslog_port = v16;
        }
        if (nvs_get_u8(h, "nwdt_en", &v8) == ESP_OK) {
            loaded.net_wdt_enabled = (v8 != 0);
        }
        uint32_t v32 = 0;
        if (nvs_get_u32(h, "nwdt_s", &v32) == ESP_OK && v32 >= 120U && v32 <= 3600U) {
            loaded.net_wdt_timeout_s = v32;
        }
    }

    read_nvs_str(h, "server_host", loaded.server_host, sizeof(loaded.server_host));
    read_nvs_str(h, "ntp_srv", loaded.ntp_server, sizeof(loaded.ntp_server));
    uint8_t ntp_en = 1;
    if (nvs_get_u8(h, "ntp_en", &ntp_en) == ESP_OK) {
        loaded.ntp_enabled = (ntp_en != 0);
    }
    read_nvs_str(h, "tz", loaded.timezone, sizeof(loaded.timezone));
    if (loaded.timezone[0] == '\0') {
        strlcpy(loaded.timezone, "UTC0", sizeof(loaded.timezone));
    }
    (void)nvs_get_u8(h, "data_bits", &loaded.data_bits);
    (void)nvs_get_u8(h, "parity", &loaded.parity);
    (void)nvs_get_u8(h, "stop_bits", &loaded.stop_bits);
    uint8_t u8v = 0;
    if (nvs_get_u8(h, "configured", &u8v) == ESP_OK) {
        loaded.configured = (u8v != 0);
    }
    u8v = 0;
    if (nvs_get_u8(h, "linked", &u8v) == ESP_OK) {
        loaded.linked = (u8v != 0);
    }

    bool lu_valid = false;
    char lu_user[DKS_SEC2_USERNAME_MAX] = {0};
    uint8_t lu_salt[DKS_SEC2_SALT_LEN] = {0};
    uint8_t lu_ver[DKS_SEC2_VERIFIER_LEN] = {0};
    uint32_t lu_gen = 0;
    size_t lu_user_len = sizeof(lu_user);
    size_t lu_salt_len = sizeof(lu_salt);
    size_t lu_ver_len = sizeof(lu_ver);
    if (nvs_get_str(h, "lu_user", lu_user, &lu_user_len) == ESP_OK &&
        lu_user[0] != '\0' &&
        nvs_get_blob(h, "lu_salt", lu_salt, &lu_salt_len) == ESP_OK &&
        lu_salt_len == DKS_SEC2_SALT_LEN &&
        nvs_get_blob(h, "lu_ver", lu_ver, &lu_ver_len) == ESP_OK &&
        lu_ver_len == DKS_SEC2_VERIFIER_LEN &&
        nvs_get_u32(h, "lu_gen", &lu_gen) == ESP_OK &&
        lu_gen > 0U) {
        lu_valid = true;
    }

    uint8_t trial_u8 = 0;
    if (nvs_get_u8(h, "trial", &trial_u8) != ESP_OK) {
        trial_u8 = 0;
    }
    uint8_t last_chg_u8 = 0;
    if (nvs_get_u8(h, "last_chg", &last_chg_u8) != ESP_OK ||
        last_chg_u8 > (uint8_t)DKS_TRIAL_CHG_REVERTED) {
        last_chg_u8 = (uint8_t)DKS_TRIAL_CHG_NONE;
    }
    bool trial_active = (trial_u8 != 0);
    bool clear_bad_trial_nvs = false;
    if (trial_active) {
        config_prev_net_t prev;
        memset(&prev, 0, sizeof(prev));
        size_t blob_sz = sizeof(prev);
        esp_err_t berr = nvs_get_blob(h, "prev_net", &prev, &blob_sz);
        if (berr != ESP_OK || blob_sz != sizeof(config_prev_net_t) ||
            prev.version != CONFIG_PREV_NET_VERSION) {
            ESP_LOGW(TAG, "Trial flag set without valid prev_net blob; clearing trial");
            trial_active = false;
            clear_bad_trial_nvs = true;
        }
    }

    nvs_close(h);

    if (clear_bad_trial_nvs) {
        nvs_handle_t h_rw;
        if (nvs_open(CONFIG_NVS_NAMESPACE, NVS_READWRITE, &h_rw) == ESP_OK) {
            if (clear_trial_keys(h_rw) == ESP_OK) {
                (void)nvs_commit(h_rw);
            }
            nvs_close(h_rw);
        }
    }

    if (loaded.server_host[0] == '\0') {
        fill_default_server_host(loaded.server_host);
    }

    if (!config_store_validate(&loaded)) {
        ESP_LOGW(TAG, "Loaded config had invalid fields; falling back to defaults");
        config_store_defaults(&loaded);
    }

    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
    s_cfg = loaded;
    s_lu_valid = lu_valid;
    if (lu_valid) {
        memcpy(s_lu_user, lu_user, sizeof(s_lu_user));
        memcpy(s_lu_salt, lu_salt, sizeof(s_lu_salt));
        memcpy(s_lu_ver, lu_ver, sizeof(s_lu_ver));
        s_lu_gen = lu_gen;
    } else {
        mbedtls_platform_zeroize(s_lu_user, sizeof(s_lu_user));
        mbedtls_platform_zeroize(s_lu_salt, sizeof(s_lu_salt));
        mbedtls_platform_zeroize(s_lu_ver, sizeof(s_lu_ver));
        s_lu_gen = 0;
    }
    s_trial_state.active = trial_active;
    s_trial_state.last_change = (dks_trial_last_change_t)last_chg_u8;
    s_trial_state.armed_uptime_s = 0;
    if (s_trial_state.active) {
        int64_t up_s = esp_timer_get_time() / 1000000LL;
        dks_trial_on_boot(&s_trial_state, up_s);
    }
    xSemaphoreGive(s_cfg_mutex);

    ESP_LOGI(TAG, "Config loaded: host=%s server=%s baud=%u %u%c%u configured=%d linked=%d",
             loaded.hostname,
             loaded.server_host[0] ? loaded.server_host : "(unset)",
             (unsigned)DKS_FIXED_BAUD_RATE,
             loaded.data_bits,
             loaded.parity == 0 ? 'N' : (loaded.parity == 1 ? 'O' : 'E'),
             loaded.stop_bits == 2 ? 2 : 1,
             loaded.configured ? 1 : 0,
             loaded.linked ? 1 : 0);
    mbedtls_platform_zeroize(&loaded, sizeof(loaded));
    return ESP_OK;
}

static void nvs_put_str(nvs_handle_t h, const char *key, const char *val, esp_err_t *err)
{
    if (*err == ESP_OK) {
        *err = nvs_set_str(h, key, val);
    }
}

static void nvs_put_u8(nvs_handle_t h, const char *key, uint8_t val, esp_err_t *err)
{
    if (*err == ESP_OK) {
        *err = nvs_set_u8(h, key, val);
    }
}

static void nvs_put_u16(nvs_handle_t h, const char *key, uint16_t val, esp_err_t *err)
{
    if (*err == ESP_OK) {
        *err = nvs_set_u16(h, key, val);
    }
}

static void nvs_put_u32(nvs_handle_t h, const char *key, uint32_t val, esp_err_t *err)
{
    if (*err == ESP_OK) {
        *err = nvs_set_u32(h, key, val);
    }
}

static void nvs_put_blob(nvs_handle_t h, const char *key, const void *val, size_t len, esp_err_t *err)
{
    if (*err == ESP_OK) {
        *err = nvs_set_blob(h, key, val, len);
    }
}

static esp_err_t write_cfg_keys(nvs_handle_t h, const bridge_config_t *cfg)
{
    esp_err_t err = ESP_OK;
    nvs_put_str(h, "wifi_ssid", cfg->wifi_ssid, &err);
    nvs_put_str(h, "wifi_pass", cfg->wifi_pass, &err);
    nvs_put_str(h, "hostname", cfg->hostname, &err);
    nvs_put_str(h, "mdns_host", cfg->mdns_hostname, &err);
    nvs_put_u8(h, "mdns_en", cfg->mdns_enabled ? 1 : 0, &err);
    nvs_put_u8(h, "eth_static", cfg->eth_use_static ? 1 : 0, &err);
    nvs_put_str(h, "eth_ip", cfg->eth_ip, &err);
    nvs_put_str(h, "eth_mask", cfg->eth_netmask, &err);
    nvs_put_str(h, "eth_gw", cfg->eth_gateway, &err);
    nvs_put_str(h, "eth_dns", cfg->eth_dns, &err);
    nvs_put_str(h, "dns1", cfg->dns_primary, &err);
    nvs_put_str(h, "dns2", cfg->dns_backup, &err);
    nvs_put_u8(h, "eth_phy", cfg->eth_phy_mode, &err);
    nvs_put_u8(h, "sys_en", cfg->syslog_enabled ? 1 : 0, &err);
    nvs_put_str(h, "sys_host", cfg->syslog_host, &err);
    nvs_put_u16(h, "sys_port", cfg->syslog_port, &err);
    nvs_put_u8(h, "nwdt_en", cfg->net_wdt_enabled ? 1 : 0, &err);
    nvs_put_u32(h, "nwdt_s", cfg->net_wdt_timeout_s, &err);
    nvs_put_str(h, "server_host", cfg->server_host, &err);
    nvs_put_str(h, "ntp_srv", cfg->ntp_server, &err);
    nvs_put_u8(h, "ntp_en", cfg->ntp_enabled ? 1 : 0, &err);
    nvs_put_str(h, "tz", cfg->timezone, &err);
    nvs_put_u8(h, "data_bits", cfg->data_bits, &err);
    nvs_put_u8(h, "parity", cfg->parity, &err);
    nvs_put_u8(h, "stop_bits", cfg->stop_bits, &err);
    nvs_put_u8(h, "configured", cfg->configured ? 1 : 0, &err);
    nvs_put_u8(h, "linked", cfg->linked ? 1 : 0, &err);
    return err;
}

static esp_err_t clear_trial_keys(nvs_handle_t h)
{
    esp_err_t err = nvs_set_u8(h, "trial", 0);
    if (err != ESP_OK) {
        return err;
    }
    esp_err_t erase_err = nvs_erase_key(h, "prev_net");
    if (erase_err != ESP_OK && erase_err != ESP_ERR_NVS_NOT_FOUND) {
        return erase_err;
    }
    return ESP_OK;
}

static esp_err_t save_to_nvs_locked(const bridge_config_t *cfg, bool clear_trial)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->server_host[0] != '\0' && !config_store_is_host_allowed(cfg->server_host)) {
        ESP_LOGW(TAG, "Rejected invalid server_host");
        return ESP_ERR_INVALID_ARG;
    }
    if (!config_store_validate(cfg)) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(CONFIG_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(RW) failed: %s", esp_err_to_name(err));
        return err;
    }

    err = write_cfg_keys(h, cfg);
    if (err == ESP_OK && clear_trial) {
        err = clear_trial_keys(h);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed saving config to NVS: %s", esp_err_to_name(err));
        nvs_close(h);
        return err;
    }

    nvs_close(h);
    return ESP_OK;
}

esp_err_t config_store_update(config_store_mutator_t fn, void *ctx)
{
    if (!fn) {
        return ESP_ERR_INVALID_ARG;
    }
    ensure_mutex();

    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
    if (s_trial_state.active) {
        /* C-1: an in-flight trial owns trial/prev_net NVS state; local edits must wait. */
        xSemaphoreGive(s_cfg_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    bridge_config_t next = s_cfg;
    const bool orig_linked = s_cfg.linked;

    esp_err_t err = fn(&next, ctx);
    if (err == ESP_OK) {
        next.linked = orig_linked;
        err = save_to_nvs_locked(&next, true);
        if (err == ESP_OK) {
            s_cfg = next;
            dks_trial_clear_local(&s_trial_state);
            s_commit_retry_pending = false;
        }
    }
    mbedtls_platform_zeroize(&next, sizeof(next));
    xSemaphoreGive(s_cfg_mutex);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Config updated in NVS");
    }
    return err;
}

esp_err_t config_store_set_local_user(const char *username,
                                      const uint8_t salt[16],
                                      const uint8_t verifier[384],
                                      uint32_t generation)
{
    if (!username || !salt || !verifier || generation == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t ulen = strlen(username);
    if (ulen == 0U || ulen >= DKS_SEC2_USERNAME_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    ensure_mutex();
    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");

    nvs_handle_t h;
    esp_err_t err = nvs_open(CONFIG_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        xSemaphoreGive(s_cfg_mutex);
        return err;
    }

    nvs_put_str(h, "lu_user", username, &err);
    nvs_put_blob(h, "lu_salt", salt, DKS_SEC2_SALT_LEN, &err);
    nvs_put_blob(h, "lu_ver", verifier, DKS_SEC2_VERIFIER_LEN, &err);
    nvs_put_u32(h, "lu_gen", generation, &err);
    nvs_put_u8(h, "linked", 1, &err);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);

    bool should_zeroize = false;
    if (err == ESP_OK) {
        should_zeroize = !s_cfg.linked;
        s_cfg.linked = true;
        s_lu_valid = true;
        memcpy(s_lu_user, username, ulen + 1U);
        memcpy(s_lu_salt, salt, DKS_SEC2_SALT_LEN);
        memcpy(s_lu_ver, verifier, DKS_SEC2_VERIFIER_LEN);
        s_lu_gen = generation;
    }
    xSemaphoreGive(s_cfg_mutex);

    if (err == ESP_OK) {
        if (should_zeroize) {
            ws_bridge_zeroize_claim_code();
        }
        ESP_LOGI(TAG, "Break-glass local user persisted (gen=%" PRIu32 ", linked=1)", generation);
    } else {
        ESP_LOGE(TAG, "Failed persisting break-glass local user: %s", esp_err_to_name(err));
    }
    return err;
}

bool config_store_is_linked(void)
{
    ensure_mutex();
    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
    bool linked = s_cfg.linked;
    xSemaphoreGive(s_cfg_mutex);
    return linked;
}

bool config_store_get_local_user(char *out_username,
                                 size_t user_cap,
                                 uint8_t out_salt[16],
                                 uint8_t out_verifier[384],
                                 uint32_t *out_generation)
{
    ensure_mutex();
    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
    bool valid = s_lu_valid;
    if (valid) {
        if (out_username && user_cap > 0U) {
            size_t len = strnlen(s_lu_user, sizeof(s_lu_user));
            if (len >= user_cap) {
                len = user_cap - 1U;
            }
            memcpy(out_username, s_lu_user, len);
            out_username[len] = '\0';
        }
        if (out_salt) {
            memcpy(out_salt, s_lu_salt, DKS_SEC2_SALT_LEN);
        }
        if (out_verifier) {
            memcpy(out_verifier, s_lu_ver, DKS_SEC2_VERIFIER_LEN);
        }
        if (out_generation) {
            *out_generation = s_lu_gen;
        }
    }
    xSemaphoreGive(s_cfg_mutex);
    return valid;
}

uint32_t config_store_get_local_user_gen(void)
{
    ensure_mutex();
    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
    uint32_t gen = s_lu_valid ? s_lu_gen : 0U;
    xSemaphoreGive(s_cfg_mutex);
    return gen;
}

esp_err_t config_store_reset(void)
{
    ensure_mutex();

    nvs_handle_t h;
    esp_err_t err = nvs_open(CONFIG_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_erase_all(h);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }

    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
    mbedtls_platform_zeroize(&s_cfg, sizeof(s_cfg));
    config_store_defaults(&s_cfg);
    s_lu_valid = false;
    mbedtls_platform_zeroize(s_lu_user, sizeof(s_lu_user));
    mbedtls_platform_zeroize(s_lu_salt, sizeof(s_lu_salt));
    mbedtls_platform_zeroize(s_lu_ver, sizeof(s_lu_ver));
    s_lu_gen = 0;
    memset(&s_trial_state, 0, sizeof(s_trial_state));
    s_trial_state.last_change = DKS_TRIAL_CHG_NONE;
    s_commit_retry_pending = false;
    xSemaphoreGive(s_cfg_mutex);

    ESP_LOGW(TAG, "Config reset to factory defaults (device identity preserved)");
    return err;
}

void config_store_get(bridge_config_t *out)
{
    if (!out) {
        return;
    }
    ensure_mutex();
    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
    *out = s_cfg;
    xSemaphoreGive(s_cfg_mutex);
}

int64_t config_store_get_clk_floor(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(CONFIG_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return 0;
    }
    int64_t val = 0;
    err = nvs_get_i64(h, "clk_floor", &val);
    nvs_close(h);
    return (err == ESP_OK) ? val : 0;
}

esp_err_t config_store_set_clk_floor(int64_t epoch_s)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(CONFIG_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(RW) for clk_floor failed: %s", esp_err_to_name(err));
        return err;
    }
    err = nvs_set_i64(h, "clk_floor", epoch_s);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t config_store_begin_trial(const bridge_config_t *new_cfg)
{
    ensure_mutex();
    if (!new_cfg) {
        return ESP_ERR_INVALID_ARG;
    }
    if (new_cfg->server_host[0] != '\0' && !config_store_is_host_allowed(new_cfg->server_host)) {
        ESP_LOGW(TAG, "Rejected invalid server_host in trial");
        return ESP_ERR_INVALID_ARG;
    }
    if (!config_store_validate(new_cfg)) {
        return ESP_ERR_INVALID_ARG;
    }

    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
    if (s_trial_state.active) {
        xSemaphoreGive(s_cfg_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    config_prev_net_t prev;
    memset(&prev, 0, sizeof(prev));
    prev.version = CONFIG_PREV_NET_VERSION;
    memcpy(prev.hostname, s_cfg.hostname, sizeof(prev.hostname));
    prev.eth_use_static = s_cfg.eth_use_static;
    memcpy(prev.eth_ip, s_cfg.eth_ip, sizeof(prev.eth_ip));
    memcpy(prev.eth_netmask, s_cfg.eth_netmask, sizeof(prev.eth_netmask));
    memcpy(prev.eth_gateway, s_cfg.eth_gateway, sizeof(prev.eth_gateway));
    memcpy(prev.eth_dns, s_cfg.eth_dns, sizeof(prev.eth_dns));
    memcpy(prev.server_host, s_cfg.server_host, sizeof(prev.server_host));

    nvs_handle_t h;
    esp_err_t err = nvs_open(CONFIG_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        xSemaphoreGive(s_cfg_mutex);
        return err;
    }

    nvs_put_blob(h, "prev_net", &prev, sizeof(prev), &err);
    nvs_put_u8(h, "trial", 1, &err);
    if (err == ESP_OK) {
        err = write_cfg_keys(h, new_cfg);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed persisting trial config: %s; restoring previous NVS keys", esp_err_to_name(err));
        (void)write_cfg_keys(h, &s_cfg);
        (void)clear_trial_keys(h);
        (void)nvs_commit(h);
    }
    nvs_close(h);

    if (err == ESP_OK) {
        s_cfg = *new_cfg;
        s_commit_retry_pending = false;
        dks_trial_begin(&s_trial_state);
        s_trial_state.armed_uptime_s = esp_timer_get_time() / 1000000LL;
        ESP_LOGI(TAG, "Trial config persisted (300s auto-revert armed)");
    }

    xSemaphoreGive(s_cfg_mutex);
    return err;
}

esp_err_t config_store_commit_trial(void)
{
    ensure_mutex();
    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
    if (!s_trial_state.active) {
        s_commit_retry_pending = false;
        xSemaphoreGive(s_cfg_mutex);
        return ESP_OK;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(CONFIG_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        s_commit_retry_pending = true;
        xSemaphoreGive(s_cfg_mutex);
        return err;
    }

    err = clear_trial_keys(h);
    if (err == ESP_OK) {
        err = nvs_set_u8(h, "last_chg", (uint8_t)DKS_TRIAL_CHG_COMMITTED);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);

    if (err == ESP_OK) {
        s_commit_retry_pending = false;
        (void)dks_trial_on_welcome(&s_trial_state);
        ESP_LOGI(TAG, "Trial config committed on welcome");
    } else {
        s_commit_retry_pending = true;
        ESP_LOGE(TAG, "Failed committing trial config: %s", esp_err_to_name(err));
    }

    xSemaphoreGive(s_cfg_mutex);
    return err;
}

void config_store_poll_commit_retry(void)
{
    ensure_mutex();
    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
    bool retry = s_commit_retry_pending && s_trial_state.active;
    xSemaphoreGive(s_cfg_mutex);
    if (retry) {
        (void)config_store_commit_trial();
    }
}

static esp_err_t revert_trial_locked(void)
{
    if (!s_trial_state.active) {
        s_commit_retry_pending = false;
        return ESP_OK;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(CONFIG_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }

    config_prev_net_t prev;
    memset(&prev, 0, sizeof(prev));
    size_t sz = sizeof(prev);
    err = nvs_get_blob(h, "prev_net", &prev, &sz);
    if (err != ESP_OK || sz != sizeof(prev) || prev.version != CONFIG_PREV_NET_VERSION) {
        ESP_LOGE(TAG, "Failed reading valid prev_net blob for trial revert: %s", esp_err_to_name(err));
        nvs_close(h);
        return (err != ESP_OK) ? err : ESP_ERR_INVALID_SIZE;
    }

    bridge_config_t reverted = s_cfg;
    memcpy(reverted.hostname, prev.hostname, sizeof(reverted.hostname));
    reverted.hostname[sizeof(reverted.hostname) - 1] = '\0';
    reverted.eth_use_static = prev.eth_use_static;
    memcpy(reverted.eth_ip, prev.eth_ip, sizeof(reverted.eth_ip));
    reverted.eth_ip[sizeof(reverted.eth_ip) - 1] = '\0';
    memcpy(reverted.eth_netmask, prev.eth_netmask, sizeof(reverted.eth_netmask));
    reverted.eth_netmask[sizeof(reverted.eth_netmask) - 1] = '\0';
    memcpy(reverted.eth_gateway, prev.eth_gateway, sizeof(reverted.eth_gateway));
    reverted.eth_gateway[sizeof(reverted.eth_gateway) - 1] = '\0';
    memcpy(reverted.eth_dns, prev.eth_dns, sizeof(reverted.eth_dns));
    reverted.eth_dns[sizeof(reverted.eth_dns) - 1] = '\0';
    memcpy(reverted.server_host, prev.server_host, sizeof(reverted.server_host));
    reverted.server_host[sizeof(reverted.server_host) - 1] = '\0';

    err = write_cfg_keys(h, &reverted);
    if (err == ESP_OK) {
        err = clear_trial_keys(h);
    }
    nvs_put_u8(h, "last_chg", (uint8_t)DKS_TRIAL_CHG_REVERTED, &err);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);

    if (err == ESP_OK) {
        s_cfg = reverted;
        s_commit_retry_pending = false;
        (void)dks_trial_on_revert(&s_trial_state);
        ESP_LOGW(TAG, "Trial config reverted to previous network/server settings");
    } else {
        ESP_LOGE(TAG, "Failed reverting trial config: %s", esp_err_to_name(err));
    }

    mbedtls_platform_zeroize(&reverted, sizeof(reverted));
    return err;
}

esp_err_t config_store_revert_trial_if_due(int64_t uptime_s, bool *out_reverted)
{
    if (out_reverted) {
        *out_reverted = false;
    }
    ensure_mutex();
    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
    if (!dks_trial_should_revert(&s_trial_state, uptime_s)) {
        xSemaphoreGive(s_cfg_mutex);
        return ESP_OK;
    }
    esp_err_t err = revert_trial_locked();
    if (err == ESP_OK && out_reverted) {
        *out_reverted = true;
    }
    xSemaphoreGive(s_cfg_mutex);
    return err;
}

const char *config_store_get_last_change_str(void)
{
    ensure_mutex();
    wdt_mutex_take(s_cfg_mutex, "s_cfg_mutex");
    dks_trial_last_change_t chg = s_trial_state.last_change;
    xSemaphoreGive(s_cfg_mutex);
    return dks_trial_last_change_str(chg);
}

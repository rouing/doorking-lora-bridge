#include "config_store.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "bridge_proto.h"
#include "esp_log.h"
#include "esp_netif_ip_addr.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "config_store";

static bridge_config_t s_cfg;
static SemaphoreHandle_t s_cfg_mutex = NULL;

static void ensure_mutex(void)
{
    if (s_cfg_mutex == NULL) {
        s_cfg_mutex = xSemaphoreCreateMutex();
    }
}

void config_store_defaults(bridge_config_t *cfg)
{
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    strncpy(cfg->hostname, CONFIG_DEFAULT_HOSTNAME, sizeof(cfg->hostname) - 1);
    cfg->eth_use_static = false;
    cfg->eth_ip[0] = '\0';
    strncpy(cfg->eth_netmask, CONFIG_DEFAULT_ETH_NETMASK, sizeof(cfg->eth_netmask) - 1);
    cfg->eth_gateway[0] = '\0';
    cfg->eth_dns[0] = '\0';
    strncpy(cfg->server_url, BRIDGE_DEFAULT_SERVER_URL, sizeof(cfg->server_url) - 1);
    cfg->server_url[sizeof(cfg->server_url) - 1] = '\0';
    cfg->baud_rate = CONFIG_DEFAULT_BAUD_RATE;
    cfg->data_bits = CONFIG_DEFAULT_DATA_BITS;
    cfg->parity = CONFIG_DEFAULT_PARITY;
    cfg->stop_bits = CONFIG_DEFAULT_STOP_BITS;
    cfg->usb_vid = 0;
    cfg->usb_pid = 0;
}

static bool is_valid_ipv4(const char *str)
{
    if (!str || str[0] == '\0') {
        return false;
    }
    esp_ip4_addr_t addr;
    return esp_netif_str_to_ip4(str, &addr) == ESP_OK;
}

bool config_store_is_host_allowed(const char *server_url)
{
    if (!server_url || strncmp(server_url, "wss://", 6) != 0) {
        return false;
    }

    for (const char *p = server_url; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c == 0x7F) {
            return false;
        }
    }

    const char *authority = server_url + 6;
    if (authority[0] == '\0') {
        return false;
    }

    const char *auth_end = authority;
    while (*auth_end != '\0' && *auth_end != '/' && *auth_end != '?' && *auth_end != '#') {
        if (*auth_end == '@') {
            return false;
        }
        auth_end++;
    }
    if (auth_end == authority) {
        return false;
    }

    const char *colon = NULL;
    for (const char *p = authority; p < auth_end; p++) {
        if (*p == ':') {
            if (colon != NULL) {
                return false;
            }
            colon = p;
        }
    }

    const char *host_end = colon ? colon : auth_end;
    size_t host_len = (size_t)(host_end - authority);
    if (host_len == 0 || host_len >= 128) {
        return false;
    }

    if (colon != NULL) {
        const char *port_str = colon + 1;
        if (port_str >= auth_end) {
            return false;
        }
        unsigned long port_val = 0;
        for (const char *p = port_str; p < auth_end; p++) {
            if (!isdigit((unsigned char)*p)) {
                return false;
            }
            port_val = port_val * 10UL + (unsigned long)(*p - '0');
            if (port_val > 65535UL) {
                return false;
            }
        }
        if (port_val == 0) {
            return false;
        }
    }

    char host[128];
    memcpy(host, authority, host_len);
    host[host_len] = '\0';

    static const char *const k_allowed_hosts[] = BRIDGE_ALLOWED_HOSTS_LIST;
    for (size_t i = 0; i < sizeof(k_allowed_hosts) / sizeof(k_allowed_hosts[0]); i++) {
        if (strcasecmp(host, k_allowed_hosts[i]) == 0) {
            return true;
        }
    }
    return false;
}

bool config_store_is_provisioned(const bridge_config_t *cfg)
{
    if (!cfg || cfg->server_url[0] == '\0') {
        return false;
    }
    return config_store_is_host_allowed(cfg->server_url);
}

bool config_store_validate(const bridge_config_t *cfg)
{
    if (!cfg) {
        return false;
    }
    if (cfg->hostname[0] == '\0') {
        return false;
    }
    if (cfg->eth_use_static) {
        if (!is_valid_ipv4(cfg->eth_ip) || !is_valid_ipv4(cfg->eth_netmask)) {
            return false;
        }
        if (cfg->eth_gateway[0] != '\0' && !is_valid_ipv4(cfg->eth_gateway)) {
            return false;
        }
        if (cfg->eth_dns[0] != '\0' && !is_valid_ipv4(cfg->eth_dns)) {
            return false;
        }
    }
    if (cfg->server_url[0] != '\0') {
        if (!config_store_is_host_allowed(cfg->server_url)) {
            return false;
        }
    }
    if (cfg->baud_rate < CONFIG_MIN_BAUD_RATE || cfg->baud_rate > CONFIG_MAX_BAUD_RATE) {
        return false;
    }
    if (cfg->data_bits != 7 && cfg->data_bits != 8) {
        return false;
    }
    if (cfg->parity > 2) {
        return false;
    }
    if (cfg->stop_bits != 0 && cfg->stop_bits != 2) {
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
        xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
        s_cfg = loaded;
        xSemaphoreGive(s_cfg_mutex);
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
        xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
        s_cfg = loaded;
        xSemaphoreGive(s_cfg_mutex);
        return err;
    }

    read_nvs_str(h, "wifi_ssid", loaded.wifi_ssid, sizeof(loaded.wifi_ssid));
    read_nvs_str(h, "wifi_pass", loaded.wifi_pass, sizeof(loaded.wifi_pass));
    read_nvs_str(h, "hostname", loaded.hostname, sizeof(loaded.hostname));

    uint8_t eth_static = 0;
    if (nvs_get_u8(h, "eth_static", &eth_static) == ESP_OK) {
        loaded.eth_use_static = (eth_static != 0);
    }
    read_nvs_str(h, "eth_ip", loaded.eth_ip, sizeof(loaded.eth_ip));
    read_nvs_str(h, "eth_mask", loaded.eth_netmask, sizeof(loaded.eth_netmask));
    read_nvs_str(h, "eth_gw", loaded.eth_gateway, sizeof(loaded.eth_gateway));
    read_nvs_str(h, "eth_dns", loaded.eth_dns, sizeof(loaded.eth_dns));

    read_nvs_str(h, "server_url", loaded.server_url, sizeof(loaded.server_url));
    (void)nvs_get_u32(h, "baud_rate", &loaded.baud_rate);
    (void)nvs_get_u8(h, "data_bits", &loaded.data_bits);
    (void)nvs_get_u8(h, "parity", &loaded.parity);
    (void)nvs_get_u8(h, "stop_bits", &loaded.stop_bits);
    (void)nvs_get_u16(h, "usb_vid", &loaded.usb_vid);
    (void)nvs_get_u16(h, "usb_pid", &loaded.usb_pid);

    nvs_close(h);

    if (loaded.server_url[0] == '\0') {
        strncpy(loaded.server_url, BRIDGE_DEFAULT_SERVER_URL, sizeof(loaded.server_url) - 1);
        loaded.server_url[sizeof(loaded.server_url) - 1] = '\0';
    }

    if (!config_store_validate(&loaded)) {
        ESP_LOGW(TAG, "Loaded config had invalid fields; falling back to defaults");
        config_store_defaults(&loaded);
    }

    xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
    s_cfg = loaded;
    xSemaphoreGive(s_cfg_mutex);

    ESP_LOGI(TAG, "Config loaded: host=%s server=%s baud=%" PRIu32 " %u%c%u vid=0x%04X pid=0x%04X",
             loaded.hostname,
             loaded.server_url[0] ? loaded.server_url : "(unset)",
             loaded.baud_rate,
             loaded.data_bits,
             loaded.parity == 0 ? 'N' : (loaded.parity == 1 ? 'O' : 'E'),
             loaded.stop_bits == 2 ? 2 : 1,
             loaded.usb_vid,
             loaded.usb_pid);
    return ESP_OK;
}

esp_err_t config_store_save(const bridge_config_t *cfg)
{
    ensure_mutex();

    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->server_url[0] != '\0' && !config_store_is_host_allowed(cfg->server_url)) {
        ESP_LOGW(TAG, "Rejected disallowed server_url host");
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

    if ((err = nvs_set_str(h, "wifi_ssid", cfg->wifi_ssid)) != ESP_OK ||
        (err = nvs_set_str(h, "wifi_pass", cfg->wifi_pass)) != ESP_OK ||
        (err = nvs_set_str(h, "hostname", cfg->hostname)) != ESP_OK ||
        (err = nvs_set_u8(h, "eth_static", cfg->eth_use_static ? 1 : 0)) != ESP_OK ||
        (err = nvs_set_str(h, "eth_ip", cfg->eth_ip)) != ESP_OK ||
        (err = nvs_set_str(h, "eth_mask", cfg->eth_netmask)) != ESP_OK ||
        (err = nvs_set_str(h, "eth_gw", cfg->eth_gateway)) != ESP_OK ||
        (err = nvs_set_str(h, "eth_dns", cfg->eth_dns)) != ESP_OK ||
        (err = nvs_set_str(h, "server_url", cfg->server_url)) != ESP_OK ||
        (err = nvs_set_u32(h, "baud_rate", cfg->baud_rate)) != ESP_OK ||
        (err = nvs_set_u8(h, "data_bits", cfg->data_bits)) != ESP_OK ||
        (err = nvs_set_u8(h, "parity", cfg->parity)) != ESP_OK ||
        (err = nvs_set_u8(h, "stop_bits", cfg->stop_bits)) != ESP_OK ||
        (err = nvs_set_u16(h, "usb_vid", cfg->usb_vid)) != ESP_OK ||
        (err = nvs_set_u16(h, "usb_pid", cfg->usb_pid)) != ESP_OK ||
        (err = nvs_commit(h)) != ESP_OK) {
        ESP_LOGE(TAG, "Failed saving config to NVS: %s", esp_err_to_name(err));
        nvs_close(h);
        return err;
    }

    nvs_close(h);

    xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
    s_cfg = *cfg;
    xSemaphoreGive(s_cfg_mutex);

    ESP_LOGI(TAG, "Config saved to NVS");
    return ESP_OK;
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

    xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
    config_store_defaults(&s_cfg);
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
    xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_cfg_mutex);
}

#include "config_store.h"

#include <inttypes.h>
#include <string.h>
#include "sdkconfig.h"
#include "dks_cfg_validate.h"
#include "dks_url_host.h"
#include "esp_log.h"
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
    strncpy(cfg->server_url, CONFIG_DKS_DEFAULT_SERVER_URL, sizeof(cfg->server_url) - 1);
    cfg->server_url[sizeof(cfg->server_url) - 1] = '\0';
    cfg->data_bits = CONFIG_DEFAULT_DATA_BITS;
    cfg->parity = CONFIG_DEFAULT_PARITY;
    cfg->stop_bits = CONFIG_DEFAULT_STOP_BITS;
    cfg->configured = false;
    cfg->linked = false;
}

bool config_store_is_host_allowed(const char *server_url)
{
    return dks_url_is_valid_wss(server_url);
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
        .server_url = cfg->server_url,
        .baud_rate = DKS_FIXED_BAUD_RATE,
        .data_bits = cfg->data_bits,
        .parity = cfg->parity,
        .stop_bits = cfg->stop_bits,
    };
    return dks_cfg_validate(&fields);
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

    nvs_close(h);

    if (loaded.server_url[0] == '\0') {
        strncpy(loaded.server_url, CONFIG_DKS_DEFAULT_SERVER_URL, sizeof(loaded.server_url) - 1);
        loaded.server_url[sizeof(loaded.server_url) - 1] = '\0';
    }

    if (!config_store_validate(&loaded)) {
        ESP_LOGW(TAG, "Loaded config had invalid fields; falling back to defaults");
        config_store_defaults(&loaded);
    }

    xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
    s_cfg = loaded;
    xSemaphoreGive(s_cfg_mutex);

    ESP_LOGI(TAG, "Config loaded: host=%s server=%s baud=%u %u%c%u configured=%d linked=%d",
             loaded.hostname,
             loaded.server_url[0] ? loaded.server_url : "(unset)",
             (unsigned)DKS_FIXED_BAUD_RATE,
             loaded.data_bits,
             loaded.parity == 0 ? 'N' : (loaded.parity == 1 ? 'O' : 'E'),
             loaded.stop_bits == 2 ? 2 : 1,
             loaded.configured ? 1 : 0,
             loaded.linked ? 1 : 0);
    return ESP_OK;
}

static esp_err_t save_to_nvs_locked(const bridge_config_t *cfg)
{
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
        (err = nvs_set_u8(h, "data_bits", cfg->data_bits)) != ESP_OK ||
        (err = nvs_set_u8(h, "parity", cfg->parity)) != ESP_OK ||
        (err = nvs_set_u8(h, "stop_bits", cfg->stop_bits)) != ESP_OK ||
        (err = nvs_set_u8(h, "configured", cfg->configured ? 1 : 0)) != ESP_OK ||
        (err = nvs_set_u8(h, "linked", cfg->linked ? 1 : 0)) != ESP_OK ||
        (err = nvs_commit(h)) != ESP_OK) {
        ESP_LOGE(TAG, "Failed saving config to NVS: %s", esp_err_to_name(err));
        nvs_close(h);
        return err;
    }

    nvs_close(h);
    return ESP_OK;
}

esp_err_t config_store_save(const bridge_config_t *cfg)
{
    ensure_mutex();
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
    esp_err_t err = save_to_nvs_locked(cfg);
    if (err == ESP_OK) {
        s_cfg = *cfg;
    }
    xSemaphoreGive(s_cfg_mutex);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Config saved to NVS");
    }
    return err;
}

esp_err_t config_store_update(config_store_mutator_t fn, void *ctx)
{
    if (!fn) {
        return ESP_ERR_INVALID_ARG;
    }
    ensure_mutex();

    xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
    bridge_config_t next = s_cfg;
    const bool orig_linked = s_cfg.linked;

    esp_err_t err = fn(&next, ctx);
    if (err == ESP_OK) {
        next.linked = orig_linked;
        err = save_to_nvs_locked(&next);
        if (err == ESP_OK) {
            s_cfg = next;
        }
    }
    xSemaphoreGive(s_cfg_mutex);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Config updated in NVS");
    }
    return err;
}

esp_err_t config_store_set_linked(bool linked)
{
    ensure_mutex();

    xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
    bridge_config_t next = s_cfg;
    next.linked = linked;
    esp_err_t err = save_to_nvs_locked(&next);
    if (err == ESP_OK) {
        s_cfg = next;
    }
    xSemaphoreGive(s_cfg_mutex);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Config linked=%d saved to NVS", linked ? 1 : 0);
    }
    return err;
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

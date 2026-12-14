#include "wifi_mgr.h"

#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "eth_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

static const char *TAG = "wifi_mgr";

#define WIFI_FALLBACK_TIMEOUT     pdMS_TO_TICKS(15000)
#define WIFI_RECONNECT_PERIOD_US  (15ULL * 1000000ULL)

#define BIT_STA_GOT_IP            BIT0
#define BIT_ETH_GOT_IP            BIT1

static EventGroupHandle_t s_wifi_events = NULL;
static SemaphoreHandle_t s_status_mutex = NULL;
static esp_timer_handle_t s_reconnect_timer = NULL;
static esp_netif_t *s_sta_netif = NULL;

static wifi_status_t s_status;
static bool s_has_sta_creds = false;
static bool s_initial_phase = false;

static void copy_str_field(uint8_t *dst, size_t dst_size, const char *src)
{
    memset(dst, 0, dst_size);
    size_t len = strnlen(src, dst_size - 1);
    memcpy(dst, src, len);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;

    if (event_base == WIFI_EVENT) {
        switch (event_id) {
        case WIFI_EVENT_STA_START:
            if (s_has_sta_creds) {
                ESP_LOGI(TAG, "STA started, connecting...");
                esp_wifi_connect();
            }
            break;

        case WIFI_EVENT_STA_DISCONNECTED: {
            wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)event_data;
            xSemaphoreTake(s_status_mutex, portMAX_DELAY);
            s_status.connected = false;
            s_status.ip_str[0] = '\0';
            s_status.rssi = 0;
            xSemaphoreGive(s_status_mutex);

            ESP_LOGW(TAG, "STA disconnected (reason=%u)", disc ? disc->reason : 0);
            if (s_has_sta_creds && s_initial_phase) {
                esp_wifi_connect();
            }
            break;
        }

        default:
            break;
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        xSemaphoreTake(s_status_mutex, portMAX_DELAY);
        s_status.connected = true;
        esp_ip4addr_ntoa(&event->ip_info.ip, s_status.ip_str, sizeof(s_status.ip_str));
        xSemaphoreGive(s_status_mutex);

        ESP_LOGI(TAG, "STA got IP: %s", s_status.ip_str);
        xEventGroupSetBits(s_wifi_events, BIT_STA_GOT_IP);
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_ETH_GOT_IP) {
        xEventGroupSetBits(s_wifi_events, BIT_ETH_GOT_IP);
    }
}

static void reconnect_timer_cb(void *arg)
{
    (void)arg;
    if (!s_has_sta_creds || s_initial_phase) {
        return;
    }

    xSemaphoreTake(s_status_mutex, portMAX_DELAY);
    bool connected = s_status.connected;
    xSemaphoreGive(s_status_mutex);

    if (!connected) {
        ESP_LOGI(TAG, "Background STA reconnect attempt...");
        esp_wifi_connect();
    }
}

esp_err_t wifi_mgr_init(const bridge_config_t *cfg)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    s_wifi_events = xEventGroupCreate();
    s_status_mutex = xSemaphoreCreateMutex();
    memset(&s_status, 0, sizeof(s_status));
    s_status.mode = WIFI_MGR_MODE_OFF;

    s_sta_netif = esp_netif_create_default_wifi_sta();

    if (s_sta_netif && cfg->hostname[0] != '\0') {
        esp_netif_set_hostname(s_sta_netif, cfg->hostname);
    }

    wifi_init_config_t wifi_init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    wifi_init_cfg.nvs_enable = 0;
    esp_err_t err = esp_wifi_init(&wifi_init_cfg);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &wifi_event_handler, NULL);
    if (err != ESP_OK) {
        return err;
    }

    /* Check if Ethernet already obtained an IP before we registered our handler */
    eth_status_t eth;
    eth_mgr_get_status(&eth);
    if (eth.has_ip) {
        xEventGroupSetBits(s_wifi_events, BIT_ETH_GOT_IP);
    }

    wifi_config_t sta_cfg = {0};
    s_has_sta_creds = (cfg->wifi_ssid[0] != '\0');
    if (s_has_sta_creds) {
        copy_str_field(sta_cfg.sta.ssid, sizeof(sta_cfg.sta.ssid), cfg->wifi_ssid);
        copy_str_field(sta_cfg.sta.password, sizeof(sta_cfg.sta.password), cfg->wifi_pass);
        sta_cfg.sta.threshold.authmode = (cfg->wifi_pass[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        strncpy(s_status.sta_ssid, cfg->wifi_ssid, sizeof(s_status.sta_ssid) - 1);
    }

    if (s_has_sta_creds) {
        s_initial_phase = true;
        s_status.mode = WIFI_MGR_MODE_STA;
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
        ESP_ERROR_CHECK(esp_wifi_start());

        ESP_LOGI(TAG, "Waiting up to 15s for Ethernet or Wi-Fi STA '%s'...", cfg->wifi_ssid);
        EventBits_t bits = xEventGroupWaitBits(
            s_wifi_events,
            BIT_STA_GOT_IP | BIT_ETH_GOT_IP,
            pdFALSE,
            pdFALSE,
            WIFI_FALLBACK_TIMEOUT
        );
        s_initial_phase = false;

        if ((bits & (BIT_STA_GOT_IP | BIT_ETH_GOT_IP)) == 0) {
            ESP_LOGW(TAG, "No Ethernet or Wi-Fi address within 15 s; continuing in station mode");
        }
    } else {
        ESP_LOGI(TAG, "No Wi-Fi credentials configured; waiting up to 15s for PoE Ethernet IP...");
        EventBits_t bits = xEventGroupWaitBits(
            s_wifi_events,
            BIT_ETH_GOT_IP,
            pdFALSE,
            pdTRUE,
            WIFI_FALLBACK_TIMEOUT
        );

        if ((bits & BIT_ETH_GOT_IP) != 0) {
            ESP_LOGI(TAG, "PoE Ethernet IP ready and no Wi-Fi SSID configured; keeping Wi-Fi off");
        } else {
            ESP_LOGW(TAG, "No Ethernet address within 15 s; Wi-Fi stays off");
        }
    }

    if (s_has_sta_creds) {
        const esp_timer_create_args_t timer_args = {
            .callback = &reconnect_timer_cb,
            .name = "wifi_reconn",
        };
        if (esp_timer_create(&timer_args, &s_reconnect_timer) == ESP_OK) {
            esp_timer_start_periodic(s_reconnect_timer, WIFI_RECONNECT_PERIOD_US);
        }
    }

    return ESP_OK;
}

void wifi_mgr_get_status(wifi_status_t *out)
{
    if (!out) {
        return;
    }
    if (!s_status_mutex) {
        memset(out, 0, sizeof(*out));
        return;
    }

    xSemaphoreTake(s_status_mutex, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_status_mutex);

    if (out->connected) {
        wifi_ap_record_t ap_info;
        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            out->rssi = ap_info.rssi;
        }
    }
}

#include "wifi_mgr.h"

#include <stdatomic.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mbedtls/platform_util.h"
#include "eth_mgr.h"
#include "ota_mgr.h"
#include "wifi_eap.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

static const char *TAG = "wifi_mgr";

#define WIFI_FALLBACK_TIMEOUT     pdMS_TO_TICKS(15000)
#define WIFI_RECONNECT_PERIOD_US  (15ULL * 1000000ULL)

#define BIT_STA_GOT_IP            BIT0
#define BIT_ETH_GOT_IP            BIT1
#define BIT_SCAN_DONE             BIT2
#define BIT_STA_DISCONNECTED      BIT3

static EventGroupHandle_t s_wifi_events = NULL;
static SemaphoreHandle_t s_status_mutex = NULL;
static esp_timer_handle_t s_reconnect_timer = NULL;
static esp_netif_t *s_sta_netif = NULL;

static wifi_status_t s_status;
static atomic_bool s_has_sta_creds = false;
static atomic_bool s_initial_phase = false;
static bool s_wifi_started = false;
static uint8_t s_last_disc_reason = 0;
/* Set from the esp_timer / sys_evt tasks; consumed by wifi_mgr_tick() on the
 * ws_supervisor task so NVS reads + esp_wifi_connect never run on shared tasks. */
static atomic_bool s_reconnect_requested = false;

static void copy_str_field(uint8_t *dst, size_t dst_size, const char *src)
{
    memset(dst, 0, dst_size);
    size_t len = strnlen(src, dst_size - 1);
    memcpy(dst, src, len);
}

#if CONFIG_DKS_ENABLE_WIRELESS
/* Apply saved WPA2/WPA3-Enterprise (EAP) settings, then connect. */
static esp_err_t wifi_connect_sta(void)
{
    esp_err_t eap_err = wifi_eap_apply_to_sta();
    if (eap_err != ESP_OK && eap_err != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "wifi_eap_apply_to_sta failed: %s", esp_err_to_name(eap_err));
        return eap_err;
    }
    return esp_wifi_connect();
}
#else
static esp_err_t wifi_connect_sta(void)
{
    return esp_wifi_connect();
}
#endif

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;

    if (event_base == WIFI_EVENT) {
        switch (event_id) {
        case WIFI_EVENT_STA_START:
            if (atomic_load_explicit(&s_has_sta_creds, memory_order_acquire)) {
                ESP_LOGI(TAG, "STA started, connecting...");
                atomic_store_explicit(&s_reconnect_requested, true, memory_order_release);
            }
            break;

        case WIFI_EVENT_STA_CONNECTED:
            if (s_sta_netif != NULL) {
                esp_err_t ll_err = esp_netif_create_ip6_linklocal(s_sta_netif);
                if (ll_err != ESP_OK) {
                    ESP_LOGW(TAG, "create_ip6_linklocal failed: %s", esp_err_to_name(ll_err));
                }
            }
            break;

        case WIFI_EVENT_STA_DISCONNECTED: {
            wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)event_data;
            uint8_t reason = disc ? disc->reason : 0;
            if (xSemaphoreTake(s_status_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
                s_status.connected = false;
                s_status.ip_str[0] = '\0';
                s_status.rssi = 0;
                s_last_disc_reason = reason;
                xSemaphoreGive(s_status_mutex);
            } else {
                ESP_LOGW(TAG, "s_status_mutex timeout on STA disconnect; status update skipped");
            }

            xEventGroupSetBits(s_wifi_events, BIT_STA_DISCONNECTED);
            ESP_LOGW(TAG, "STA disconnected (reason=%u)", reason);
            if (atomic_load_explicit(&s_has_sta_creds, memory_order_acquire) && atomic_load_explicit(&s_initial_phase, memory_order_acquire)) {
                atomic_store_explicit(&s_reconnect_requested, true, memory_order_release);
            }
            break;
        }

        case WIFI_EVENT_SCAN_DONE:
            xEventGroupSetBits(s_wifi_events, BIT_SCAN_DONE);
            break;

        default:
            break;
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        if (xSemaphoreTake(s_status_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
            s_status.connected = true;
            esp_ip4addr_ntoa(&event->ip_info.ip, s_status.ip_str, sizeof(s_status.ip_str));
            xSemaphoreGive(s_status_mutex);
        } else {
            ESP_LOGW(TAG, "s_status_mutex timeout on GOT_IP; status update skipped");
        }

        bridge_config_t cfg;
        config_store_get(&cfg);
        if (cfg.dns_primary[0] != '\0') {
            wifi_mgr_apply_dns(&cfg);
        }

        ESP_LOGI(TAG, "STA got IP: %s", s_status.ip_str);
        xEventGroupSetBits(s_wifi_events, BIT_STA_GOT_IP);
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_ETH_GOT_IP) {
        xEventGroupSetBits(s_wifi_events, BIT_ETH_GOT_IP);
    }
}

static void reconnect_timer_cb(void *arg)
{
    (void)arg;
    if (!atomic_load_explicit(&s_has_sta_creds, memory_order_acquire) || atomic_load_explicit(&s_initial_phase, memory_order_acquire)) {
        return;
    }

    xSemaphoreTake(s_status_mutex, portMAX_DELAY);
    bool connected = s_status.connected;
    xSemaphoreGive(s_status_mutex);

    if (!connected) {
        ESP_LOGI(TAG, "Background STA reconnect attempt...");
        atomic_store_explicit(&s_reconnect_requested, true, memory_order_release);
    }
}

void wifi_mgr_tick(void)
{
    if (atomic_exchange_explicit(&s_reconnect_requested, false, memory_order_acq_rel)) {
        (void)wifi_connect_sta();
    }
}

esp_err_t wifi_mgr_init(const bridge_config_t *cfg)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    s_wifi_events = xEventGroupCreate();
    s_status_mutex = xSemaphoreCreateMutex();
    if (s_wifi_events == NULL || s_status_mutex == NULL) {
        if (s_wifi_events != NULL) {
            vEventGroupDelete(s_wifi_events);
            s_wifi_events = NULL;
        }
        if (s_status_mutex != NULL) {
            vSemaphoreDelete(s_status_mutex);
            s_status_mutex = NULL;
        }
        return ESP_ERR_NO_MEM;
    }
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
    atomic_store_explicit(&s_has_sta_creds, (cfg->wifi_ssid[0] != '\0'), memory_order_release);
    if (atomic_load_explicit(&s_has_sta_creds, memory_order_acquire)) {
        copy_str_field(sta_cfg.sta.ssid, sizeof(sta_cfg.sta.ssid), cfg->wifi_ssid);
        copy_str_field(sta_cfg.sta.password, sizeof(sta_cfg.sta.password), cfg->wifi_pass);
        sta_cfg.sta.threshold.authmode = (cfg->wifi_pass[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        sta_cfg.sta.pmf_cfg.capable = true;
        sta_cfg.sta.pmf_cfg.required = false;
        sta_cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
        strncpy(s_status.sta_ssid, cfg->wifi_ssid, sizeof(s_status.sta_ssid) - 1);
    }

    if (atomic_load_explicit(&s_has_sta_creds, memory_order_acquire)) {
        atomic_store_explicit(&s_initial_phase, true, memory_order_release);
        s_status.mode = WIFI_MGR_MODE_STA;
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        esp_err_t cfg_err = esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
        mbedtls_platform_zeroize(&sta_cfg, sizeof(sta_cfg));
        ESP_ERROR_CHECK(cfg_err);
        ESP_ERROR_CHECK(esp_wifi_start());
        s_wifi_started = true;

        ESP_LOGI(TAG, "Waiting up to 15s for Ethernet or Wi-Fi STA '%s'...", cfg->wifi_ssid);
        EventBits_t bits = xEventGroupWaitBits(
            s_wifi_events,
            BIT_STA_GOT_IP | BIT_ETH_GOT_IP,
            pdFALSE,
            pdFALSE,
            WIFI_FALLBACK_TIMEOUT
        );
        atomic_store_explicit(&s_initial_phase, false, memory_order_release);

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

    if (atomic_load_explicit(&s_has_sta_creds, memory_order_acquire)) {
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

static int64_t s_last_rssi_us = 0;

void wifi_mgr_get_status(wifi_status_t *out)
{
    if (!out) {
        return;
    }
    if (!s_status_mutex) {
        memset(out, 0, sizeof(*out));
        return;
    }

    int64_t now_us = esp_timer_get_time();
    bool need_rssi = false;

    xSemaphoreTake(s_status_mutex, portMAX_DELAY);
    *out = s_status;
    if (out->connected && !ota_mgr_is_active() &&
        (s_last_rssi_us == 0 || (now_us - s_last_rssi_us) >= 15000000LL)) {
        s_last_rssi_us = now_us;
        need_rssi = true;
    }
    xSemaphoreGive(s_status_mutex);

    if (need_rssi) {
        wifi_ap_record_t ap_info;
        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            out->rssi = ap_info.rssi;
            xSemaphoreTake(s_status_mutex, portMAX_DELAY);
            s_status.rssi = ap_info.rssi;
            xSemaphoreGive(s_status_mutex);
        }
    }
}

esp_err_t wifi_mgr_scan(wifi_ap_record_t *records, uint16_t max_records, uint16_t *found_out)
{
    if (!records || max_records == 0 || !found_out) {
        return ESP_ERR_INVALID_ARG;
    }
    *found_out = 0;

    if (!s_wifi_events || !s_status_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    if (!s_wifi_started) {
        esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err != ESP_OK) {
            return err;
        }
        err = esp_wifi_start();
        if (err != ESP_OK) {
            return err;
        }
        s_wifi_started = true;
        xSemaphoreTake(s_status_mutex, portMAX_DELAY);
        s_status.mode = WIFI_MGR_MODE_STA;
        xSemaphoreGive(s_status_mutex);
    }

    xEventGroupClearBits(s_wifi_events, BIT_SCAN_DONE);
    wifi_scan_config_t scan_cfg = {
        .show_hidden = false,
    };
    esp_err_t err = esp_wifi_scan_start(&scan_cfg, false);
    if (err != ESP_OK) {
        return err;
    }

    bool wdt_sub = (esp_task_wdt_status(NULL) == ESP_OK);
    int64_t deadline_us = esp_timer_get_time() + 15000LL * 1000LL;
    bool scan_done = false;
    while (esp_timer_get_time() < deadline_us) {
        if (wdt_sub) {
            (void)esp_task_wdt_reset();
        }
        EventBits_t bits = xEventGroupWaitBits(
            s_wifi_events, BIT_SCAN_DONE, pdTRUE, pdTRUE, pdMS_TO_TICKS(1000));
        if ((bits & BIT_SCAN_DONE) != 0) {
            scan_done = true;
            break;
        }
    }
    if (!scan_done) {
        (void)esp_wifi_scan_stop();
        return ESP_ERR_TIMEOUT;
    }

    uint16_t ap_num = 0;
    err = esp_wifi_scan_get_ap_num(&ap_num);
    if (err != ESP_OK) {
        return err;
    }

    uint16_t cap = max_records > 20 ? 20 : max_records;
    uint16_t count = ap_num < cap ? ap_num : cap;
    if (count > 0) {
        err = esp_wifi_scan_get_ap_records(&count, records);
        if (err != ESP_OK) {
            return err;
        }
    }
    if (ap_num > count) {
        (void)esp_wifi_clear_ap_list();
    }

    /* Sort descending by RSSI */
    for (uint16_t i = 1; i < count; i++) {
        wifi_ap_record_t key = records[i];
        int j = (int)i - 1;
        while (j >= 0 && records[j].rssi < key.rssi) {
            records[j + 1] = records[j];
            j--;
        }
        records[j + 1] = key;
    }

    *found_out = count;
    return ESP_OK;
}

static void restore_prev_sta(const wifi_config_t *prev_cfg,
                             bool have_prev_cfg,
                             bool prev_has_creds,
                             wifi_mgr_mode_t prev_mode,
                             const char *prev_ssid)
{
    (void)esp_wifi_disconnect();
    if (have_prev_cfg) {
        (void)esp_wifi_set_config(WIFI_IF_STA, (wifi_config_t *)prev_cfg);
    }
    xSemaphoreTake(s_status_mutex, portMAX_DELAY);
    atomic_store_explicit(&s_has_sta_creds, prev_has_creds, memory_order_release);
    s_status.mode = prev_mode;
    s_status.connected = false;
    s_status.ip_str[0] = '\0';
    s_status.rssi = 0;
    strncpy(s_status.sta_ssid, prev_ssid ? prev_ssid : "", sizeof(s_status.sta_ssid) - 1);
    s_status.sta_ssid[sizeof(s_status.sta_ssid) - 1] = '\0';
    xSemaphoreGive(s_status_mutex);
    if (prev_has_creds) {
        (void)wifi_connect_sta();
    }
}

void wifi_mgr_restore_from_config(const bridge_config_t *cfg)
{
    if (!cfg || !s_wifi_started || !s_status_mutex) {
        return;
    }
    (void)esp_wifi_disconnect();

    wifi_config_t sta_cfg = {0};
    bool has_creds = (cfg->wifi_ssid[0] != '\0');
    if (has_creds) {
        copy_str_field(sta_cfg.sta.ssid, sizeof(sta_cfg.sta.ssid), cfg->wifi_ssid);
        copy_str_field(sta_cfg.sta.password, sizeof(sta_cfg.sta.password), cfg->wifi_pass);
        sta_cfg.sta.threshold.authmode =
            (cfg->wifi_pass[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        sta_cfg.sta.pmf_cfg.capable = true;
        sta_cfg.sta.pmf_cfg.required = false;
        sta_cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    }
    (void)esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
    mbedtls_platform_zeroize(&sta_cfg, sizeof(sta_cfg));

    xSemaphoreTake(s_status_mutex, portMAX_DELAY);
    atomic_store_explicit(&s_has_sta_creds, has_creds, memory_order_release);
    s_status.mode = has_creds ? WIFI_MGR_MODE_STA : WIFI_MGR_MODE_OFF;
    s_status.connected = false;
    s_status.ip_str[0] = '\0';
    s_status.rssi = 0;
    if (has_creds) {
        strncpy(s_status.sta_ssid, cfg->wifi_ssid, sizeof(s_status.sta_ssid) - 1);
        s_status.sta_ssid[sizeof(s_status.sta_ssid) - 1] = '\0';
    } else {
        s_status.sta_ssid[0] = '\0';
    }
    xSemaphoreGive(s_status_mutex);

    if (has_creds) {
        (void)wifi_connect_sta();
    }
}

static esp_err_t try_join_impl(const char *ssid, const char *pass, uint32_t timeout_ms,
                               const char **reason_out, wifi_config_t *prev_cfg)
{
    if (reason_out) {
        *reason_out = "invalid_arg";
    }
    if (!ssid || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_wifi_events || !s_status_mutex) {
        if (reason_out) {
            *reason_out = "not_initialized";
        }
        return ESP_ERR_INVALID_STATE;
    }

    if (!s_wifi_started) {
        esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err != ESP_OK) {
            if (reason_out) {
                *reason_out = "wifi_start_failed";
            }
            return err;
        }
        err = esp_wifi_start();
        if (err != ESP_OK) {
            if (reason_out) {
                *reason_out = "wifi_start_failed";
            }
            return err;
        }
        s_wifi_started = true;
    }

    bool have_prev_cfg = (esp_wifi_get_config(WIFI_IF_STA, prev_cfg) == ESP_OK);
    xSemaphoreTake(s_status_mutex, portMAX_DELAY);
    bool prev_has_creds = atomic_load_explicit(&s_has_sta_creds, memory_order_acquire);
    wifi_mgr_mode_t prev_mode = s_status.mode;
    char prev_ssid[33];
    memcpy(prev_ssid, s_status.sta_ssid, sizeof(prev_ssid));
    xSemaphoreGive(s_status_mutex);

    (void)esp_wifi_disconnect();

    wifi_config_t sta_cfg = {0};
    copy_str_field(sta_cfg.sta.ssid, sizeof(sta_cfg.sta.ssid), ssid);
    if (pass && pass[0] != '\0') {
        copy_str_field(sta_cfg.sta.password, sizeof(sta_cfg.sta.password), pass);
        sta_cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
        sta_cfg.sta.pmf_cfg.capable = true;
        sta_cfg.sta.pmf_cfg.required = false;
        sta_cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    } else {
        sta_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    }

    esp_err_t err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK) {
        if (reason_out) {
            *reason_out = "storage_failed";
        }
        restore_prev_sta(prev_cfg, have_prev_cfg, prev_has_creds, prev_mode, prev_ssid);
        return err;
    }
    err = esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
    mbedtls_platform_zeroize(&sta_cfg, sizeof(sta_cfg));
    if (err != ESP_OK) {
        if (reason_out) {
            *reason_out = "config_failed";
        }
        restore_prev_sta(prev_cfg, have_prev_cfg, prev_has_creds, prev_mode, prev_ssid);
        return err;
    }

    xSemaphoreTake(s_status_mutex, portMAX_DELAY);
    atomic_store_explicit(&s_has_sta_creds, true, memory_order_release);
    s_status.mode = WIFI_MGR_MODE_STA;
    s_status.connected = false;
    s_status.ip_str[0] = '\0';
    strncpy(s_status.sta_ssid, ssid, sizeof(s_status.sta_ssid) - 1);
    s_status.sta_ssid[sizeof(s_status.sta_ssid) - 1] = '\0';
    s_last_disc_reason = 0;
    xSemaphoreGive(s_status_mutex);

    xEventGroupClearBits(s_wifi_events, BIT_STA_GOT_IP | BIT_STA_DISCONNECTED);
    err = wifi_connect_sta();
    if (err != ESP_OK) {
        if (reason_out) {
            *reason_out = "connect_failed";
        }
        restore_prev_sta(prev_cfg, have_prev_cfg, prev_has_creds, prev_mode, prev_ssid);
        return err;
    }

    if (timeout_ms == 0) {
        timeout_ms = 20000;
    }
    bool wdt_sub = (esp_task_wdt_status(NULL) == ESP_OK);
    int64_t deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000LL;
    while (esp_timer_get_time() < deadline_us) {
        if (wdt_sub) {
            (void)esp_task_wdt_reset();
        }
        int64_t rem_ms = (deadline_us - esp_timer_get_time()) / 1000LL;
        if (rem_ms <= 0) {
            break;
        }
        uint32_t slice_ms = (rem_ms > 1000LL) ? 1000U : (uint32_t)rem_ms;
        EventBits_t bits = xEventGroupWaitBits(
            s_wifi_events,
            BIT_STA_GOT_IP | BIT_STA_DISCONNECTED,
            pdFALSE,
            pdFALSE,
            pdMS_TO_TICKS(slice_ms));
        if ((bits & BIT_STA_GOT_IP) != 0) {
            if (reason_out) {
                *reason_out = "ok";
            }
            return ESP_OK;
        }
        if ((bits & BIT_STA_DISCONNECTED) != 0) {
            break;
        }
    }

    xSemaphoreTake(s_status_mutex, portMAX_DELAY);
    uint8_t disc_reason = s_last_disc_reason;
    xSemaphoreGive(s_status_mutex);

    if (reason_out) {
        if (disc_reason == WIFI_REASON_NO_AP_FOUND) {
            *reason_out = "ap_not_found";
        } else if (disc_reason == WIFI_REASON_AUTH_FAIL ||
                   disc_reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
                   disc_reason == WIFI_REASON_HANDSHAKE_TIMEOUT) {
            *reason_out = "auth_failed";
        } else if (disc_reason != 0) {
            *reason_out = "connect_failed";
        } else {
            *reason_out = "timeout";
        }
    }
    restore_prev_sta(prev_cfg, have_prev_cfg, prev_has_creds, prev_mode, prev_ssid);
    return ESP_FAIL;
}

esp_err_t wifi_mgr_try_join(const char *ssid, const char *pass, uint32_t timeout_ms, const char **reason_out)
{
    wifi_config_t prev_cfg = {0};
    esp_err_t err = try_join_impl(ssid, pass, timeout_ms, reason_out, &prev_cfg);
    mbedtls_platform_zeroize(&prev_cfg, sizeof(prev_cfg));
    return err;
}

void wifi_mgr_apply_dns(const bridge_config_t *cfg)
{
    if (!s_sta_netif || !cfg || cfg->dns_primary[0] == '\0') {
        return;
    }
    esp_netif_dns_info_t dns_info = {0};
    if (esp_netif_str_to_ip4(cfg->dns_primary, &dns_info.ip.u_addr.ip4) == ESP_OK) {
        dns_info.ip.type = ESP_IPADDR_TYPE_V4;
        esp_err_t err = esp_netif_set_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &dns_info);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "esp_netif_set_dns_info(MAIN) failed: %s", esp_err_to_name(err));
        }
    }
    if (cfg->dns_backup[0] != '\0') {
        esp_netif_dns_info_t dns2 = {0};
        if (esp_netif_str_to_ip4(cfg->dns_backup, &dns2.ip.u_addr.ip4) == ESP_OK) {
            dns2.ip.type = ESP_IPADDR_TYPE_V4;
            esp_err_t err = esp_netif_set_dns_info(s_sta_netif, ESP_NETIF_DNS_BACKUP, &dns2);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "esp_netif_set_dns_info(BACKUP) failed: %s", esp_err_to_name(err));
            }
        }
    }
}

esp_netif_t *wifi_mgr_get_netif(void)
{
    return s_sta_netif;
}

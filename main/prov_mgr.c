#include "prov_mgr.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "bridge_proto.h"
#include "cJSON.h"
#include "config_store.h"
#include "device_identity.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "prov_ble.h"
#include "usb_serial_host.h"
#include "ws_bridge.h"

static const char *TAG = "prov_mgr";

static SemaphoreHandle_t s_mutex = NULL;
static TaskHandle_t s_worker_task = NULL;
static prov_state_cb_t s_state_cb = NULL;

static bool s_open = false;
static bool s_boot_window_active = false;
static bool s_ble_active = false;
static int64_t s_window_end_us = 0;
static int64_t s_identify_end_us = 0;
static int64_t s_deferred_close_us = 0;
static int64_t s_deferred_reboot_us = 0;

static void notify_state_cb(bool prov_open)
{
    if (!s_state_cb) {
        return;
    }
    bridge_config_t cfg;
    config_store_get(&cfg);
    s_state_cb(prov_open, config_store_is_provisioned(&cfg));
}

static void prov_mgr_worker_task(void *arg)
{
    (void)arg;

    while (true) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));

        int64_t now_us = esp_timer_get_time();
        bool want_open = false;
        bool need_start_ble = false;
        bool need_stop_ble = false;
        bool need_reboot = false;
        bool state_changed = false;

        xSemaphoreTake(s_mutex, portMAX_DELAY);

        if (s_deferred_close_us > 0 && now_us >= s_deferred_close_us) {
            s_deferred_close_us = 0;
            if (s_open) {
                s_open = false;
                s_window_end_us = 0;
                state_changed = true;
            }
        }

        if (s_open && s_window_end_us > 0 && now_us >= s_window_end_us) {
            ESP_LOGI(TAG, "Provisioning window expired");
            s_open = false;
            s_boot_window_active = false;
            s_window_end_us = 0;
            state_changed = true;
        }

        bool check_boot_close = (s_open && s_boot_window_active);
        xSemaphoreGive(s_mutex);

        if (check_boot_close) {
            ws_bridge_status_t ws;
            ws_bridge_get_status(&ws);
            if (ws.server_reached && ws.authenticated &&
                (ws.server_state == BRIDGE_SERVER_STATE_UNASSIGNED ||
                 ws.server_state == BRIDGE_SERVER_STATE_ASSIGNED)) {
                xSemaphoreTake(s_mutex, portMAX_DELAY);
                if (s_open && s_boot_window_active) {
                    ESP_LOGI(TAG, "Server reached (state=%s); closing boot provisioning window",
                             ws_bridge_server_state_str(ws.server_state));
                    s_open = false;
                    s_boot_window_active = false;
                    s_window_end_us = 0;
                    state_changed = true;
                }
                xSemaphoreGive(s_mutex);
            }
        }

        xSemaphoreTake(s_mutex, portMAX_DELAY);
        want_open = s_open;
#ifdef CONFIG_DKS_ENABLE_WIRELESS
        if (want_open && !s_ble_active) {
            need_start_ble = true;
        } else if (!want_open && s_ble_active) {
            need_stop_ble = true;
        }
#endif

        if (s_deferred_reboot_us > 0 && now_us >= s_deferred_reboot_us) {
            s_deferred_reboot_us = 0;
            need_reboot = true;
        }

        xSemaphoreGive(s_mutex);

#ifdef CONFIG_DKS_ENABLE_WIRELESS
        if (need_start_ble) {
            esp_err_t err = prov_ble_start();
            if (err == ESP_OK) {
                xSemaphoreTake(s_mutex, portMAX_DELAY);
                s_ble_active = true;
                xSemaphoreGive(s_mutex);
                notify_state_cb(true);
            } else {
                ESP_LOGE(TAG, "prov_ble_start failed: %s", esp_err_to_name(err));
                if (state_changed) {
                    notify_state_cb(want_open);
                }
            }
        } else if (need_stop_ble) {
            prov_ble_stop();
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            s_ble_active = false;
            xSemaphoreGive(s_mutex);
            notify_state_cb(false);
        } else if (state_changed) {
            notify_state_cb(want_open);
        }
#else
        (void)need_start_ble;
        (void)need_stop_ble;
        if (state_changed) {
            notify_state_cb(want_open);
        }
#endif

        if (need_reboot) {
            if (s_ble_active) {
                prov_ble_stop();
                s_ble_active = false;
            }
            ESP_LOGW(TAG, "Provisioning rebooting device to apply configuration...");
            vTaskDelay(pdMS_TO_TICKS(100));
            esp_restart();
        }
    }
}

esp_err_t prov_mgr_init(prov_state_cb_t state_cb)
{
    s_state_cb = state_cb;
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
        if (!s_mutex) {
            return ESP_ERR_NO_MEM;
        }
    }

    if (!s_worker_task) {
        if (xTaskCreate(prov_mgr_worker_task, "prov_mgr", 4096, NULL, 5, &s_worker_task) != pdPASS) {
            return ESP_ERR_NO_MEM;
        }
    }

    /* Open 10-minute boot provisioning window while server has not been reached or state is pending */
    int64_t now_us = esp_timer_get_time();
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_open = true;
    s_boot_window_active = true;
    s_deferred_close_us = 0;
    s_window_end_us = now_us + (int64_t)BRIDGE_PROV_BOOT_WINDOW_S * 1000000LL;
    xSemaphoreGive(s_mutex);

    ESP_LOGI(TAG, "Opened %ds boot provisioning window", BRIDGE_PROV_BOOT_WINDOW_S);
    if (s_worker_task) {
        xTaskNotifyGive(s_worker_task);
    }

    return ESP_OK;
}

void prov_mgr_open(uint32_t duration_s)
{
    if (!s_mutex || duration_s == 0) {
        return;
    }

    int64_t now_us = esp_timer_get_time();
    int64_t new_end_us = now_us + (int64_t)duration_s * 1000000LL;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_open = true;
    s_boot_window_active = false;
    s_deferred_close_us = 0;
    if (new_end_us > s_window_end_us) {
        s_window_end_us = new_end_us;
    }
    xSemaphoreGive(s_mutex);

    ESP_LOGI(TAG, "Provisioning window opened for %" PRIu32 "s", duration_s);
    if (s_worker_task) {
        xTaskNotifyGive(s_worker_task);
    }
}

void prov_mgr_close(void)
{
    if (!s_mutex) {
        return;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_open = false;
    s_boot_window_active = false;
    s_window_end_us = 0;
    s_deferred_close_us = 0;
    xSemaphoreGive(s_mutex);

    ESP_LOGI(TAG, "Provisioning window closed");
    if (s_worker_task) {
        xTaskNotifyGive(s_worker_task);
    }
}

bool prov_mgr_is_open(void)
{
    if (!s_mutex) {
        return false;
    }
    int64_t now_us = esp_timer_get_time();
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool open = s_open && (s_window_end_us == 0 || now_us < s_window_end_us);
    xSemaphoreGive(s_mutex);
    return open;
}

uint32_t prov_mgr_remaining_s(void)
{
    if (!s_mutex) {
        return 0;
    }
    int64_t now_us = esp_timer_get_time();
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    uint32_t rem = 0;
    if (s_open && s_window_end_us > now_us) {
        rem = (uint32_t)((s_window_end_us - now_us + 999999LL) / 1000000LL);
    }
    xSemaphoreGive(s_mutex);
    return rem;
}

void prov_mgr_trigger_identify_s(uint32_t seconds)
{
    if (!s_mutex) {
        return;
    }
    if (seconds < 1) {
        seconds = 1;
    } else if (seconds > 60) {
        seconds = 60;
    }
    int64_t now_us = esp_timer_get_time();
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_identify_end_us = now_us + (int64_t)seconds * 1000000LL;
    bool open = s_open;
    xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "Identify LED blink triggered (%" PRIu32 "s)", seconds);
    notify_state_cb(open);
}

void prov_mgr_trigger_identify(void)
{
    prov_mgr_trigger_identify_s(BRIDGE_IDENTIFY_BLINK_MS / 1000);
}

bool prov_mgr_is_identifying(void)
{
    if (!s_mutex) {
        return false;
    }
    int64_t now_us = esp_timer_get_time();
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool active = (s_identify_end_us > now_us);
    xSemaphoreGive(s_mutex);
    return active;
}

static esp_err_t write_cjson_to_buf(cJSON *root, char *out, size_t out_size)
{
    if (!root || !out || out_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    char *printed = cJSON_PrintUnformatted(root);
    if (!printed) {
        return ESP_ERR_NO_MEM;
    }
    size_t len = strlen(printed);
    if (len + 1 > out_size) {
        cJSON_free(printed);
        return ESP_ERR_NO_MEM;
    }
    memcpy(out, printed, len + 1);
    cJSON_free(printed);
    return ESP_OK;
}

static esp_err_t write_error_json(const char *err_code, char *out, size_t out_size)
{
    int n = snprintf(out, out_size, "{\"ok\":false,\"error\":\"%s\"}", err_code);
    if (n <= 0 || (size_t)n >= out_size) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t prov_mgr_build_info_json(char *out, size_t out_size)
{
    if (!out || out_size < 64) {
        return ESP_ERR_INVALID_ARG;
    }

    bridge_config_t cfg;
    ws_bridge_status_t ws;
    config_store_get(&cfg);
    ws_bridge_get_status(&ws);

    bool provisioned = config_store_is_provisioned(&cfg);
    bool prov_open = prov_mgr_is_open();
    uint32_t rem_s = prov_mgr_remaining_s();

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return ESP_ERR_NO_MEM;
    }

    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddStringToObject(root, "deviceId", device_identity_get_id());
    cJSON_AddStringToObject(root, "publicKeySpkiB64", device_identity_get_pubkey_spki_b64());
    cJSON_AddStringToObject(root, "firmware", esp_app_get_description()->version);
    cJSON_AddStringToObject(root, "state", provisioned ? "provisioned" : "unprovisioned");
    cJSON_AddBoolToObject(root, "provOpen", prov_open);
    cJSON_AddNumberToObject(root, "provRemainingS", (double)rem_s);

    cJSON *st = cJSON_AddObjectToObject(root, "status");
    if (st) {
        cJSON_AddBoolToObject(st, "netUp", ws.net_up);
        cJSON_AddBoolToObject(st, "dnsOk", ws.dns_ok);
        cJSON_AddBoolToObject(st, "tlsOk", ws.tls_ok);
        cJSON_AddBoolToObject(st, "serverReached", ws.server_reached);
        cJSON_AddBoolToObject(st, "authenticated", ws.authenticated);
        cJSON_AddStringToObject(st, "serverState", ws_bridge_server_state_str(ws.server_state));
        cJSON_AddBoolToObject(st, "serialReady", ws.serial_ready);
        cJSON_AddStringToObject(st, "lastError", ws.last_error);
    }

    esp_err_t err = write_cjson_to_buf(root, out, out_size);
    cJSON_Delete(root);
    return err;
}

static void copy_optional_str(const cJSON *json, const char *key, char *dst, size_t dst_size, bool allow_empty)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(json, key);
    if (it != NULL && cJSON_IsString(it) && it->valuestring != NULL) {
        if (allow_empty || it->valuestring[0] != '\0') {
            strncpy(dst, it->valuestring, dst_size - 1);
            dst[dst_size - 1] = '\0';
        }
    }
}

esp_err_t prov_mgr_handle_json(const char *req_json, char *resp_buf, size_t resp_size)
{
    if (!req_json || !resp_buf || resp_size < 64) {
        return ESP_ERR_INVALID_ARG;
    }

    cJSON *root = cJSON_Parse(req_json);
    if (!root || !cJSON_IsObject(root)) {
        if (root) {
            cJSON_Delete(root);
        }
        return write_error_json("invalid_json", resp_buf, resp_size);
    }

    const cJSON *op_item = cJSON_GetObjectItemCaseSensitive(root, "op");
    if (!cJSON_IsString(op_item) || !op_item->valuestring) {
        cJSON_Delete(root);
        return write_error_json("unknown_op", resp_buf, resp_size);
    }

    const char *op = op_item->valuestring;

    if (strcmp(op, "info") == 0) {
        cJSON_Delete(root);
        return prov_mgr_build_info_json(resp_buf, resp_size);
    }

    if (!prov_mgr_is_open()) {
        cJSON_Delete(root);
        return write_error_json("provisioning_window_closed", resp_buf, resp_size);
    }

    if (strcmp(op, "identify") == 0) {
        uint32_t seconds = BRIDGE_IDENTIFY_BLINK_MS / 1000;
        const cJSON *sec_item = cJSON_GetObjectItemCaseSensitive(root, "seconds");
        if (sec_item != NULL && cJSON_IsNumber(sec_item) && sec_item->valueint > 0) {
            seconds = (uint32_t)sec_item->valueint;
        }
        cJSON_Delete(root);
        prov_mgr_trigger_identify_s(seconds);
        int n = snprintf(resp_buf, resp_size, "{\"ok\":true,\"op\":\"identify\"}");
        return (n > 0 && (size_t)n < resp_size) ? ESP_OK : ESP_ERR_NO_MEM;
    }

    if (strcmp(op, "configure") == 0) {
        bridge_config_t cur;
        config_store_get(&cur);
        bridge_config_t next = cur;

        const cJSON *srv = cJSON_GetObjectItemCaseSensitive(root, "serverUrl");
        if (srv != NULL) {
            if (!cJSON_IsString(srv) || !srv->valuestring) {
                cJSON_Delete(root);
                return write_error_json("invalid_server_url", resp_buf, resp_size);
            }
            if (srv->valuestring[0] != '\0' && !config_store_is_host_allowed(srv->valuestring)) {
                cJSON_Delete(root);
                return write_error_json("server_host_not_allowed", resp_buf, resp_size);
            }
            strncpy(next.server_url, srv->valuestring, sizeof(next.server_url) - 1);
            next.server_url[sizeof(next.server_url) - 1] = '\0';
        }

        const cJSON *baud = cJSON_GetObjectItemCaseSensitive(root, "baudRate");
        if (baud != NULL) {
            if (!cJSON_IsNumber(baud) || baud->valueint < CONFIG_MIN_BAUD_RATE || baud->valueint > CONFIG_MAX_BAUD_RATE) {
                cJSON_Delete(root);
                return write_error_json("invalid_baud_rate", resp_buf, resp_size);
            }
            next.baud_rate = (uint32_t)baud->valueint;
        }

        const cJSON *eth_static = cJSON_GetObjectItemCaseSensitive(root, "ethUseStatic");
        if (eth_static != NULL && cJSON_IsBool(eth_static)) {
            next.eth_use_static = cJSON_IsTrue(eth_static);
        }

        copy_optional_str(root, "wifiSsid", next.wifi_ssid, sizeof(next.wifi_ssid), true);
        copy_optional_str(root, "wifiPass", next.wifi_pass, sizeof(next.wifi_pass), false);
        copy_optional_str(root, "ethIp", next.eth_ip, sizeof(next.eth_ip), true);
        copy_optional_str(root, "ethNetmask", next.eth_netmask, sizeof(next.eth_netmask), true);
        copy_optional_str(root, "ethGateway", next.eth_gateway, sizeof(next.eth_gateway), true);
        copy_optional_str(root, "ethDns", next.eth_dns, sizeof(next.eth_dns), true);
        copy_optional_str(root, "hostname", next.hostname, sizeof(next.hostname), false);

        cJSON_Delete(root);

        if (!config_store_validate(&next)) {
            return write_error_json("invalid_config", resp_buf, resp_size);
        }

        esp_err_t save_err = config_store_save(&next);
        if (save_err != ESP_OK) {
            return write_error_json("save_failed", resp_buf, resp_size);
        }

        (void)usb_serial_host_apply_line_coding(next.baud_rate, next.data_bits, next.parity, next.stop_bits);

        bool provisioned = config_store_is_provisioned(&next);
        bool reboot_required = (cur.eth_use_static != next.eth_use_static) ||
                               (strcmp(cur.eth_ip, next.eth_ip) != 0) ||
                               (strcmp(cur.eth_netmask, next.eth_netmask) != 0) ||
                               (strcmp(cur.eth_gateway, next.eth_gateway) != 0) ||
                               (strcmp(cur.eth_dns, next.eth_dns) != 0) ||
                               (strcmp(cur.wifi_ssid, next.wifi_ssid) != 0) ||
                               (strcmp(cur.wifi_pass, next.wifi_pass) != 0) ||
                               (strcmp(cur.hostname, next.hostname) != 0) ||
                               (strcmp(cur.server_url, next.server_url) != 0);

        int64_t now_us = esp_timer_get_time();
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        if (provisioned && s_open) {
            /* Defer window close slightly so the response flushes over BLE/Serial/HTTP first */
            s_deferred_close_us = now_us + 500000LL;
        }
        if (reboot_required) {
            s_deferred_reboot_us = now_us + 1200000LL;
        }
        xSemaphoreGive(s_mutex);

        if (s_worker_task) {
            xTaskNotifyGive(s_worker_task);
        }

        int n = snprintf(resp_buf, resp_size,
                         "{\"ok\":true,\"op\":\"configure\",\"provisioned\":%s,\"rebootRequired\":%s}",
                         provisioned ? "true" : "false",
                         reboot_required ? "true" : "false");
        return (n > 0 && (size_t)n < resp_size) ? ESP_OK : ESP_ERR_NO_MEM;
    }

    cJSON_Delete(root);
    return write_error_json("unknown_op", resp_buf, resp_size);
}

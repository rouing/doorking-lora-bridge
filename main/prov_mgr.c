#include "prov_mgr.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "sdkconfig.h"
#include "bridge_proto.h"
#include "cJSON.h"
#include "config_store.h"
#include "device_identity.h"
#include "dks_carrier_fields.h"
#include "dks_info_json.h"
#include "dks_url_host.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "eth_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "restart_gate.h"
#include "usb_serial_host.h"
#include "ws_bridge.h"

#ifdef CONFIG_DKS_ENABLE_WIRELESS
#include "prov_ble.h"
#include "wifi_mgr.h"
#endif

static const char *TAG = "prov_mgr";

static SemaphoreHandle_t s_mutex = NULL;
#ifdef CONFIG_DKS_ENABLE_WIRELESS
static TaskHandle_t s_worker_task = NULL;
static bool s_ble_active = false;
#endif
static int64_t s_identify_end_us = 0;

static dks_prov_carrier_t to_core_carrier(prov_carrier_t carrier)
{
    switch (carrier) {
    case PROV_CARRIER_BLE:
        return DKS_CARRIER_BLE;
    case PROV_CARRIER_LAN:
        return DKS_CARRIER_LAN;
    case PROV_CARRIER_LAN_SEC2:
        return DKS_CARRIER_LAN_SEC2;
    case PROV_CARRIER_BLE_SEC2:
        return DKS_CARRIER_BLE_SEC2;
    case PROV_CARRIER_UART:
        return DKS_CARRIER_UART;
    default:
        return DKS_CARRIER_LAN;
    }
}

#ifdef CONFIG_DKS_ENABLE_WIRELESS
static void prov_mgr_worker_task(void *arg)
{
    (void)arg;
    uint32_t wait_ms = 500U;

    while (true) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));

        bridge_config_t cfg;
        config_store_get(&cfg);

        bool need_start_ble = false;
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        if (!cfg.linked && !s_ble_active) {
            need_start_ble = true;
        }
        xSemaphoreGive(s_mutex);

        if (need_start_ble) {
            esp_err_t err = prov_ble_start();
            if (err == ESP_OK) {
                xSemaphoreTake(s_mutex, portMAX_DELAY);
                s_ble_active = true;
                xSemaphoreGive(s_mutex);
                wait_ms = 500U;
            } else {
                ESP_LOGE(TAG, "prov_ble_start failed: %s (backing off 30s)", esp_err_to_name(err));
                wait_ms = 30000U;
            }
        } else {
            wait_ms = 500U;
        }
    }
}
#endif

esp_err_t prov_mgr_init(void)
{
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
        if (!s_mutex) {
            return ESP_ERR_NO_MEM;
        }
    }

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    if (!s_worker_task) {
        if (xTaskCreate(prov_mgr_worker_task, "prov_mgr", 4096, NULL, 5, &s_worker_task) != pdPASS) {
            return ESP_ERR_NO_MEM;
        }
    }
    xTaskNotifyGive(s_worker_task);
#endif

    return ESP_OK;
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
    xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "Identify triggered (%" PRIu32 "s)", seconds);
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

static esp_err_t write_error_json(const char *err_code, char *out, size_t out_size)
{
    int n = snprintf(out, out_size, "{\"ok\":false,\"error\":\"%s\"}", err_code);
    if (n <= 0 || (size_t)n >= out_size) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static esp_err_t write_field_not_allowed_json(const char *field, char *out, size_t out_size)
{
    cJSON *obj = cJSON_CreateObject();
    if (!obj) {
        return write_error_json("field_not_allowed", out, out_size);
    }
    cJSON_AddBoolToObject(obj, "ok", false);
    cJSON_AddStringToObject(obj, "error", "field_not_allowed");
    cJSON_AddStringToObject(obj, "field", field ? field : "");
    bool ok = cJSON_PrintPreallocated(obj, out, (int)out_size, false);
    cJSON_Delete(obj);
    return ok ? ESP_OK : ESP_ERR_NO_MEM;
}

static const char *derive_server_stage(const ws_bridge_status_t *ws)
{
    if (!ws->net_up) {
        return "no_network";
    }
    if (!ws->dns_ok) {
        return "dns";
    }
    if (!ws->tls_ok) {
        return "tls";
    }
    if (!ws->server_reached) {
        return "upgrade";
    }
    if (!ws->authenticated) {
        return "auth";
    }
    return "connected";
}

esp_err_t prov_mgr_build_info_json(char *out, size_t out_size)
{
    if (!out || out_size < 64) {
        return ESP_ERR_INVALID_ARG;
    }

    bridge_config_t cfg;
    ws_bridge_status_t ws;
    eth_status_t eth;
    config_store_get(&cfg);
    ws_bridge_get_status(&ws);
    eth_mgr_get_status(&eth);

    bool is_wifi = false;
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    wifi_status_t wsts;
    wifi_mgr_get_status(&wsts);
    is_wifi = wsts.connected;
    const bool wireless_enabled = true;
#else
    const bool wireless_enabled = false;
#endif

    const char *net_link = "none";
    if (is_wifi) {
        net_link = "wifi";
    } else if (eth.link_up || eth.has_ip) {
        net_link = "ethernet";
    }

    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    char chip_rev[16];
    snprintf(chip_rev, sizeof(chip_rev), "%u.%u",
             (unsigned)(chip_info.revision / 100U),
             (unsigned)(chip_info.revision % 100U));

    const char *ble_reason = NULL;
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    if (s_mutex) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        bool ble_on = s_ble_active;
        xSemaphoreGive(s_mutex);
        if (ble_on) {
            ble_reason = cfg.linked ? "offline" : "unlinked";
        }
    }
#endif

    char claim_buf[10] = {0};
    const char *claim_code = (!cfg.linked && ws_bridge_get_claim_code(claim_buf)) ? claim_buf : NULL;

    const dks_info_params_t params = {
        .device_id = device_identity_get_id(),
        .firmware = esp_app_get_description()->version,
        .board_variant = CONFIG_DKS_BOARD_VARIANT,
        .chip_rev = chip_rev,
        .key_source = device_identity_get_key_source(),
        .configured = cfg.configured,
        .linked = cfg.linked,
        .sec2_required = cfg.linked,
        .identifying = prov_mgr_is_identifying(),
        .ble_reason = ble_reason,
        .claim_code = claim_code,
        .wireless_enabled = wireless_enabled,
        .ext_led_gpio = CONFIG_DKS_EXT_LED_GPIO,
        .ext_btn_gpio = CONFIG_DKS_EXT_BTN_GPIO,
        .net_link = net_link,
        .eth_use_static = cfg.eth_use_static,
        .hostname = cfg.hostname,
        .server_url = cfg.server_url,
        .server_stage = derive_server_stage(&ws),
        .server_state = ws_bridge_server_state_str(ws.server_state),
        .serial_ready = ws.serial_ready,
    };

    return dks_info_format_json(&params, out, out_size) ? ESP_OK : ESP_ERR_NO_MEM;
}

static bool is_valid_hostname_str(const char *s)
{
    if (!s) {
        return false;
    }
    size_t len = strlen(s);
    if (len < 1U || len > 32U) {
        return false;
    }
    if (s[0] == '-' || s[len - 1U] == '-') {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool copy_ipv4_field(const cJSON *item, char *dst, size_t dst_size, bool allow_empty)
{
    if (!cJSON_IsString(item) || !item->valuestring) {
        return false;
    }
    size_t len = strlen(item->valuestring);
    if (len >= dst_size) {
        return false;
    }
    if (len == 0U) {
        if (!allow_empty) {
            return false;
        }
        dst[0] = '\0';
        return true;
    }
    if (!dks_ipv4_parse(item->valuestring, NULL)) {
        return false;
    }
    memcpy(dst, item->valuestring, len + 1U);
    return true;
}

esp_err_t prov_mgr_handle_json(prov_carrier_t carrier, const char *req_json,
                               char *resp_buf, size_t resp_size)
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
#ifdef CONFIG_DKS_ENABLE_WIRELESS
        const bool wireless_enabled = true;
#else
        const bool wireless_enabled = false;
#endif
        const dks_prov_carrier_t core_carrier = to_core_carrier(carrier);

        for (const cJSON *child = root->child; child != NULL; child = child->next) {
            if (!child->string) {
                continue;
            }
            if (strcmp(child->string, "op") == 0) {
                continue;
            }
            if (!dks_carrier_field_allowed(core_carrier, wireless_enabled, child->string)) {
                esp_err_t err = write_field_not_allowed_json(child->string, resp_buf, resp_size);
                cJSON_Delete(root);
                return err;
            }
        }

        bridge_config_t cur;
        config_store_get(&cur);
        bridge_config_t next = cur;

        const cJSON *srv = cJSON_GetObjectItemCaseSensitive(root, "serverUrl");
        if (srv != NULL) {
            if (!cJSON_IsString(srv) || !srv->valuestring) {
                cJSON_Delete(root);
                return write_error_json("invalid_server_url", resp_buf, resp_size);
            }
            size_t srv_len = strlen(srv->valuestring);
            if (srv_len >= sizeof(next.server_url) ||
                (srv_len > 0U && !dks_url_is_valid_wss(srv->valuestring))) {
                cJSON_Delete(root);
                return write_error_json("invalid_server_url", resp_buf, resp_size);
            }
            memcpy(next.server_url, srv->valuestring, srv_len + 1U);
        }

        const cJSON *eth_static = cJSON_GetObjectItemCaseSensitive(root, "ethUseStatic");
        if (eth_static != NULL) {
            if (!cJSON_IsBool(eth_static)) {
                cJSON_Delete(root);
                return write_error_json("invalid_ipv4", resp_buf, resp_size);
            }
            next.eth_use_static = cJSON_IsTrue(eth_static);
        }

        const cJSON *it = NULL;
        if ((it = cJSON_GetObjectItemCaseSensitive(root, "ethIp")) != NULL &&
            !copy_ipv4_field(it, next.eth_ip, sizeof(next.eth_ip), true)) {
            cJSON_Delete(root);
            return write_error_json("invalid_ipv4", resp_buf, resp_size);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(root, "ethNetmask")) != NULL &&
            !copy_ipv4_field(it, next.eth_netmask, sizeof(next.eth_netmask), true)) {
            cJSON_Delete(root);
            return write_error_json("invalid_ipv4", resp_buf, resp_size);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(root, "ethGateway")) != NULL &&
            !copy_ipv4_field(it, next.eth_gateway, sizeof(next.eth_gateway), true)) {
            cJSON_Delete(root);
            return write_error_json("invalid_ipv4", resp_buf, resp_size);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(root, "ethDns")) != NULL &&
            !copy_ipv4_field(it, next.eth_dns, sizeof(next.eth_dns), true)) {
            cJSON_Delete(root);
            return write_error_json("invalid_ipv4", resp_buf, resp_size);
        }
        if (next.eth_use_static) {
            if (!dks_ipv4_parse(next.eth_ip, NULL) ||
                !dks_ipv4_parse(next.eth_netmask, NULL) ||
                (next.eth_gateway[0] != '\0' && !dks_ipv4_parse(next.eth_gateway, NULL)) ||
                (next.eth_dns[0] != '\0' && !dks_ipv4_parse(next.eth_dns, NULL))) {
                cJSON_Delete(root);
                return write_error_json("invalid_ipv4", resp_buf, resp_size);
            }
        }

        if ((it = cJSON_GetObjectItemCaseSensitive(root, "hostname")) != NULL) {
            if (!cJSON_IsString(it) || !it->valuestring || !is_valid_hostname_str(it->valuestring)) {
                cJSON_Delete(root);
                return write_error_json("invalid_hostname", resp_buf, resp_size);
            }
            size_t hlen = strlen(it->valuestring);
            memcpy(next.hostname, it->valuestring, hlen + 1U);
        }

        const cJSON *wifi_clear = cJSON_GetObjectItemCaseSensitive(root, "wifiClear");
        if (wifi_clear != NULL) {
            if (!cJSON_IsBool(wifi_clear)) {
                cJSON_Delete(root);
                return write_error_json("invalid_wifi", resp_buf, resp_size);
            }
            if (cJSON_IsTrue(wifi_clear)) {
                next.wifi_ssid[0] = '\0';
                next.wifi_pass[0] = '\0';
            }
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(root, "wifiSsid")) != NULL) {
            if (!cJSON_IsString(it) || !it->valuestring) {
                cJSON_Delete(root);
                return write_error_json("invalid_wifi", resp_buf, resp_size);
            }
            size_t slen = strlen(it->valuestring);
            if (slen < 1U || slen > 32U || slen >= sizeof(next.wifi_ssid)) {
                cJSON_Delete(root);
                return write_error_json("invalid_wifi", resp_buf, resp_size);
            }
            memcpy(next.wifi_ssid, it->valuestring, slen + 1U);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(root, "wifiPass")) != NULL) {
            if (!cJSON_IsString(it) || !it->valuestring) {
                cJSON_Delete(root);
                return write_error_json("invalid_wifi", resp_buf, resp_size);
            }
            size_t plen = strlen(it->valuestring);
            if ((plen != 0U && (plen < 8U || plen > 63U)) || plen >= sizeof(next.wifi_pass)) {
                cJSON_Delete(root);
                return write_error_json("invalid_wifi", resp_buf, resp_size);
            }
            memcpy(next.wifi_pass, it->valuestring, plen + 1U);
        }

        cJSON_Delete(root);

        if (!config_store_validate(&next)) {
            return write_error_json("invalid_hostname", resp_buf, resp_size);
        }

        bool restart_required = (cur.eth_use_static != next.eth_use_static) ||
                                (strcmp(cur.eth_ip, next.eth_ip) != 0) ||
                                (strcmp(cur.eth_netmask, next.eth_netmask) != 0) ||
                                (strcmp(cur.eth_gateway, next.eth_gateway) != 0) ||
                                (strcmp(cur.eth_dns, next.eth_dns) != 0) ||
                                (strcmp(cur.wifi_ssid, next.wifi_ssid) != 0) ||
                                (strcmp(cur.wifi_pass, next.wifi_pass) != 0) ||
                                (strcmp(cur.hostname, next.hostname) != 0) ||
                                (strcmp(cur.server_url, next.server_url) != 0);

        if (restart_required) {
            dks_restart_action_t action = dks_restart_gate_reserve(DKS_RESTART_COMMAND);
            if (action != DKS_RESTART_PROCEED) {
                const char *err_code = dks_restart_refusal_code(action);
                return write_error_json(err_code ? err_code : "busy", resp_buf, resp_size);
            }
        }

        next.configured = true;
        esp_err_t save_err = config_store_save(&next);
        if (save_err != ESP_OK) {
            if (restart_required) {
                dks_restart_gate_release();
            }
            return write_error_json("save_failed", resp_buf, resp_size);
        }

        if (restart_required) {
            esp_err_t r_err = dks_restart_gate_commit_ms(DKS_RESTART_REASON_CONFIGURE, 1200);
            if (r_err != ESP_OK) {
                return write_error_json("internal_error", resp_buf, resp_size);
            }
        }

        int n = snprintf(resp_buf, resp_size,
                         "{\"ok\":true,\"op\":\"configure\",\"configured\":true,\"restart\":%s}",
                         restart_required ? "true" : "false");
        return (n > 0 && (size_t)n < resp_size) ? ESP_OK : ESP_ERR_NO_MEM;
    }

    cJSON_Delete(root);
    return write_error_json("unknown_op", resp_buf, resp_size);
}

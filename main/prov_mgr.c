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
#include "dks_ota_policy.h"
#include "dks_proto_msg.h"
#include "dks_url_host.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "eth_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "ota_mgr.h"
#include "restart_gate.h"
#include "sec2_mgr.h"
#include "usb_serial_host.h"
#include "ws_bridge.h"

#ifdef CONFIG_DKS_ENABLE_WIRELESS
#include "dks_bt_policy.h"
#include "dks_sec2_session.h"
#include "prov_ble.h"
#include "wifi_mgr.h"
#endif

static const char *TAG = "prov_mgr";

static SemaphoreHandle_t s_mutex = NULL;
/* Serialises decide-and-apply of BLE start/stop (supervisor, admin, console callers). Lock order:
 * s_bt_apply_mutex -> s_mutex. Never taken from the NimBLE host task. */
static SemaphoreHandle_t s_bt_apply_mutex = NULL;
#ifdef CONFIG_DKS_ENABLE_WIRELESS
static dks_bt_policy_t s_bt_policy;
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

static inline bool carrier_is_ble(prov_carrier_t c)
{
    return dks_prov_carrier_is_ble(to_core_carrier(c));
}

#ifdef CONFIG_DKS_ENABLE_WIRELESS
static void apply_bt_action_locked(const dks_bt_action_t *act, bool was_active)
{
    if (!act) {
        return;
    }
    if (act->should_start_adv && !was_active) {
        bool started = (prov_ble_start() == ESP_OK);
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        s_ble_active = started;
        if (!started) {
            /* Let the policy retry advertising on its next transition. */
            s_bt_policy.ble_active = false;
        }
        xSemaphoreGive(s_mutex);
    } else if (act->should_stop_adv && was_active) {
        prov_ble_stop();
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        s_ble_active = false;
        xSemaphoreGive(s_mutex);
    }
}

#define BT_APPLY_SLICE_MS     1000U
#define BT_APPLY_MAX_SLICES   15U

/* Bounded (15 s) take of s_bt_apply_mutex in 1 s slices, feeding the TWDT on each wait slice
 * so a stalled NimBLE/SDIO call cannot trigger a watchdog panic. */
static bool take_bt_apply_bounded(void)
{
    if (!s_bt_apply_mutex) {
        return false;
    }
    for (uint32_t i = 0; i < BT_APPLY_MAX_SLICES; i++) {
        if (xSemaphoreTake(s_bt_apply_mutex, pdMS_TO_TICKS(BT_APPLY_SLICE_MS)) == pdTRUE) {
            return true;
        }
        if (esp_task_wdt_status(NULL) == ESP_OK) {
            (void)esp_task_wdt_reset();
        }
        if (i == 4U || i == 9U) {
            ESP_LOGW(TAG, "s_bt_apply_mutex contended >%u s; retrying", (unsigned)(i + 1U));
        }
    }
    ESP_LOGE(TAG, "s_bt_apply_mutex timed out after %u s", (unsigned)BT_APPLY_MAX_SLICES);
    return false;
}

/* Reconcile actual hardware BLE state (s_ble_active) with desired policy (s_bt_policy.ble_active).
 * Caller must hold s_bt_apply_mutex and must NOT hold s_mutex. */
static void reconcile_bt_locked(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool desired = s_bt_policy.ble_active;
    bool actual = s_ble_active;
    xSemaphoreGive(s_mutex);

    if (desired == actual) {
        return;
    }
    dks_bt_action_t act = {
        .adv_enabled = desired,
        .should_start_adv = desired && !actual,
        .should_stop_adv = !desired && actual,
    };
    apply_bt_action_locked(&act, actual);
}

void prov_mgr_bt_tick(uint64_t now_s)
{
    if (!s_mutex || !s_bt_apply_mutex) {
        return;
    }
    bool sess_active = sec2_mgr_is_session_active(DKS_SEC2_TRANSPORT_BLE);
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    (void)dks_bt_policy_tick(&s_bt_policy, sess_active, now_s);
    xSemaphoreGive(s_mutex);
    if (xSemaphoreTake(s_bt_apply_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        return; /* retry next tick; never block the TWDT-subscribed supervisor */
    }
    reconcile_bt_locked();
    xSemaphoreGive(s_bt_apply_mutex);
}

void prov_mgr_on_ws_welcome(void)
{
    if (!s_mutex) {
        return;
    }
    uint64_t now_s = (uint64_t)(esp_timer_get_time() / 1000000ULL);
    bool sess_active = sec2_mgr_is_session_active(DKS_SEC2_TRANSPORT_BLE);
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    (void)dks_bt_policy_set_ws_connected(&s_bt_policy, true, sess_active, now_s);
    xSemaphoreGive(s_mutex);
    if (!take_bt_apply_bounded()) {
        return;
    }
    reconcile_bt_locked();
    xSemaphoreGive(s_bt_apply_mutex);
}

void prov_mgr_on_ws_disconnect(void)
{
    if (!s_mutex) {
        return;
    }
    uint64_t now_s = (uint64_t)(esp_timer_get_time() / 1000000ULL);
    bool sess_active = sec2_mgr_is_session_active(DKS_SEC2_TRANSPORT_BLE);
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    (void)dks_bt_policy_set_ws_connected(&s_bt_policy, false, sess_active, now_s);
    xSemaphoreGive(s_mutex);
    if (!take_bt_apply_bounded()) {
        return;
    }
    reconcile_bt_locked();
    xSemaphoreGive(s_bt_apply_mutex);
}

void prov_mgr_on_linked_changed(bool linked)
{
    if (!s_mutex) {
        return;
    }
    uint64_t now_s = (uint64_t)(esp_timer_get_time() / 1000000ULL);
    bool sess_active = sec2_mgr_is_session_active(DKS_SEC2_TRANSPORT_BLE);
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    (void)dks_bt_policy_set_linked(&s_bt_policy, linked, sess_active, now_s);
    xSemaphoreGive(s_mutex);
    if (!take_bt_apply_bounded()) {
        return;
    }
    reconcile_bt_locked();
    xSemaphoreGive(s_bt_apply_mutex);
}

dks_bt_manual_result_t prov_mgr_ble_manual_start(void)
{
    if (!s_mutex) {
        return DKS_BT_MANUAL_IGNORED_UNLINKED;
    }
    uint64_t now_s = (uint64_t)(esp_timer_get_time() / 1000000ULL);
    dks_bt_action_t act = {0};
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    dks_bt_manual_result_t res = dks_bt_policy_manual_start(&s_bt_policy, now_s, &act);
    xSemaphoreGive(s_mutex);
    if (!take_bt_apply_bounded()) {
        return res;
    }
    reconcile_bt_locked();
    xSemaphoreGive(s_bt_apply_mutex);
    return res;
}

bool prov_mgr_ble_set_enabled(bool enabled)
{
    if (!s_mutex || !s_bt_apply_mutex) {
        return false;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_bt_policy.ble_active = enabled;
    xSemaphoreGive(s_mutex);
    if (!take_bt_apply_bounded()) {
        return prov_mgr_is_ble_active();
    }
    reconcile_bt_locked();
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool now_active = s_ble_active;
    xSemaphoreGive(s_mutex);
    xSemaphoreGive(s_bt_apply_mutex);
    return now_active;
}

bool prov_mgr_is_ble_active(void)
{
    if (!s_mutex) {
        return false;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool active = s_ble_active;
    xSemaphoreGive(s_mutex);
    return active;
}
#endif

esp_err_t prov_mgr_init(void)
{
    if (!s_bt_apply_mutex) {
        s_bt_apply_mutex = xSemaphoreCreateMutex();
        if (!s_bt_apply_mutex) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
        if (!s_mutex) {
            return ESP_ERR_NO_MEM;
        }
    }

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    const bool linked = config_store_is_linked();
    uint64_t now_s = (uint64_t)(esp_timer_get_time() / 1000000ULL);
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    dks_bt_policy_init(&s_bt_policy, linked, now_s);
    bool need_start = s_bt_policy.ble_active;
    xSemaphoreGive(s_mutex);
    if (need_start) {
        xSemaphoreTake(s_bt_apply_mutex, portMAX_DELAY);
        bool started = (prov_ble_start() == ESP_OK);
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        s_ble_active = started;
        if (!started) {
            s_bt_policy.ble_active = false;
        }
        xSemaphoreGive(s_mutex);
        xSemaphoreGive(s_bt_apply_mutex);
    }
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

esp_err_t prov_mgr_build_info_json(char *out, size_t out_size, bool include_claim_code)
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
        dks_bt_reason_t r = s_bt_policy.reason;
        xSemaphoreGive(s_mutex);
        if (ble_on) {
            ble_reason = dks_bt_reason_str(r);
        }
    }
#endif

    char claim_buf[10] = {0};
    const char *claim_code = (dks_prov_include_claim_code(!include_claim_code, cfg.linked) &&
                              ws_bridge_get_claim_code(claim_buf))
                                 ? claim_buf
                                 : NULL;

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

    esp_err_t fmt_err = dks_info_format_json(&params, out, out_size) ? ESP_OK : ESP_ERR_NO_MEM;
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return fmt_err;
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

typedef struct {
    const cJSON *root;
    bool restart_required;
    bool gate_reserved;
    const char *err_code;
} prov_configure_ctx_t;

static esp_err_t apply_configure_impl(bridge_config_t *next, const bridge_config_t *cur_p, prov_configure_ctx_t *ctx)
{
    const cJSON *root = ctx->root;
    const bridge_config_t *const cur = cur_p;

    const cJSON *srv = cJSON_GetObjectItemCaseSensitive(root, "serverUrl");
    if (srv != NULL) {
        if (!cJSON_IsString(srv) || !srv->valuestring) {
            ctx->err_code = "invalid_server_url";
            return ESP_ERR_INVALID_ARG;
        }
        size_t srv_len = strlen(srv->valuestring);
        if (srv_len >= sizeof(next->server_url) ||
            (srv_len > 0U && !dks_url_is_valid_wss(srv->valuestring))) {
            ctx->err_code = "invalid_server_url";
            return ESP_ERR_INVALID_ARG;
        }
        memcpy(next->server_url, srv->valuestring, srv_len + 1U);
    }

    const cJSON *eth_static = cJSON_GetObjectItemCaseSensitive(root, "ethUseStatic");
    if (eth_static != NULL) {
        if (!cJSON_IsBool(eth_static)) {
            ctx->err_code = "invalid_ipv4";
            return ESP_ERR_INVALID_ARG;
        }
        next->eth_use_static = cJSON_IsTrue(eth_static);
    }

    const cJSON *it = NULL;
    if ((it = cJSON_GetObjectItemCaseSensitive(root, "ethIp")) != NULL &&
        !copy_ipv4_field(it, next->eth_ip, sizeof(next->eth_ip), true)) {
        ctx->err_code = "invalid_ipv4";
        return ESP_ERR_INVALID_ARG;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(root, "ethNetmask")) != NULL &&
        !copy_ipv4_field(it, next->eth_netmask, sizeof(next->eth_netmask), true)) {
        ctx->err_code = "invalid_ipv4";
        return ESP_ERR_INVALID_ARG;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(root, "ethGateway")) != NULL &&
        !copy_ipv4_field(it, next->eth_gateway, sizeof(next->eth_gateway), true)) {
        ctx->err_code = "invalid_ipv4";
        return ESP_ERR_INVALID_ARG;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(root, "ethDns")) != NULL &&
        !copy_ipv4_field(it, next->eth_dns, sizeof(next->eth_dns), true)) {
        ctx->err_code = "invalid_ipv4";
        return ESP_ERR_INVALID_ARG;
    }
    if (next->eth_use_static) {
        if (!dks_ipv4_parse(next->eth_ip, NULL) ||
            !dks_ipv4_parse(next->eth_netmask, NULL) ||
            (next->eth_gateway[0] != '\0' && !dks_ipv4_parse(next->eth_gateway, NULL)) ||
            (next->eth_dns[0] != '\0' && !dks_ipv4_parse(next->eth_dns, NULL))) {
            ctx->err_code = "invalid_ipv4";
            return ESP_ERR_INVALID_ARG;
        }
    }

    if ((it = cJSON_GetObjectItemCaseSensitive(root, "hostname")) != NULL) {
        if (!cJSON_IsString(it) || !it->valuestring || !is_valid_hostname_str(it->valuestring)) {
            ctx->err_code = "invalid_hostname";
            return ESP_ERR_INVALID_ARG;
        }
        size_t hlen = strlen(it->valuestring);
        memcpy(next->hostname, it->valuestring, hlen + 1U);
    }

    const cJSON *wifi_clear = cJSON_GetObjectItemCaseSensitive(root, "wifiClear");
    if (wifi_clear != NULL) {
        if (!cJSON_IsBool(wifi_clear)) {
            ctx->err_code = "invalid_wifi";
            return ESP_ERR_INVALID_ARG;
        }
        if (cJSON_IsTrue(wifi_clear)) {
            next->wifi_ssid[0] = '\0';
            next->wifi_pass[0] = '\0';
        }
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(root, "wifiSsid")) != NULL) {
        if (!cJSON_IsString(it) || !it->valuestring) {
            ctx->err_code = "invalid_wifi";
            return ESP_ERR_INVALID_ARG;
        }
        size_t slen = strlen(it->valuestring);
        if (slen < 1U || slen > 32U || slen >= sizeof(next->wifi_ssid)) {
            ctx->err_code = "invalid_wifi";
            return ESP_ERR_INVALID_ARG;
        }
        memcpy(next->wifi_ssid, it->valuestring, slen + 1U);
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(root, "wifiPass")) != NULL) {
        if (!cJSON_IsString(it) || !it->valuestring) {
            ctx->err_code = "invalid_wifi";
            return ESP_ERR_INVALID_ARG;
        }
        size_t plen = strlen(it->valuestring);
        if ((plen != 0U && (plen < 8U || plen > 63U)) || plen >= sizeof(next->wifi_pass)) {
            ctx->err_code = "invalid_wifi";
            return ESP_ERR_INVALID_ARG;
        }
        memcpy(next->wifi_pass, it->valuestring, plen + 1U);
    }

    if (!config_store_validate(next)) {
        ctx->err_code = "invalid_hostname";
        return ESP_ERR_INVALID_ARG;
    }

    ctx->restart_required = (cur->eth_use_static != next->eth_use_static) ||
                            (strcmp(cur->eth_ip, next->eth_ip) != 0) ||
                            (strcmp(cur->eth_netmask, next->eth_netmask) != 0) ||
                            (strcmp(cur->eth_gateway, next->eth_gateway) != 0) ||
                            (strcmp(cur->eth_dns, next->eth_dns) != 0) ||
                            (strcmp(cur->wifi_ssid, next->wifi_ssid) != 0) ||
                            (strcmp(cur->wifi_pass, next->wifi_pass) != 0) ||
                            (strcmp(cur->hostname, next->hostname) != 0) ||
                            (strcmp(cur->server_url, next->server_url) != 0);

    if (ctx->restart_required) {
        dks_restart_action_t action = dks_restart_gate_reserve(DKS_RESTART_COMMAND);
        if (action != DKS_RESTART_PROCEED) {
            const char *err_code = dks_restart_refusal_code(action);
            ctx->err_code = err_code ? err_code : "busy";
            return ESP_ERR_INVALID_STATE;
        }
        ctx->gate_reserved = true;
    }

    next->configured = true;
    return ESP_OK;
}

static esp_err_t apply_configure_mutator(bridge_config_t *next, void *raw_ctx)
{
    bridge_config_t snapshot = *next;
    esp_err_t err = apply_configure_impl(next, &snapshot, (prov_configure_ctx_t *)raw_ctx);
    mbedtls_platform_zeroize(&snapshot, sizeof(snapshot));
    return err;
}

esp_err_t prov_mgr_handle_json(prov_carrier_t carrier, const char *req_json,
                               char *resp_buf, size_t resp_size)
{
    if (!req_json || !resp_buf || resp_size < 64) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!dks_json_check_depth(req_json, 16U)) {
        return write_error_json("invalid_json", resp_buf, resp_size);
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
        bool include_claim_code = dks_prov_include_claim_code(carrier_is_ble(carrier), config_store_is_linked());
        return prov_mgr_build_info_json(resp_buf, resp_size, include_claim_code);
    }

    if (strcmp(op, "logout") == 0) {
        cJSON_Delete(root);
        if (carrier != PROV_CARRIER_LAN_SEC2 && carrier != PROV_CARRIER_BLE_SEC2) {
            return write_error_json("unknown_op", resp_buf, resp_size);
        }
        sec2_mgr_request_logout(carrier == PROV_CARRIER_BLE_SEC2 ? DKS_SEC2_TRANSPORT_BLE
                                                                 : DKS_SEC2_TRANSPORT_LAN);
        int n = snprintf(resp_buf, resp_size, "{\"ok\":true,\"op\":\"logout\"}");
        return (n > 0 && (size_t)n < resp_size) ? ESP_OK : ESP_ERR_NO_MEM;
    }

    if (config_store_is_linked() &&
        (carrier == PROV_CARRIER_LAN || carrier == PROV_CARRIER_BLE)) {
        cJSON_Delete(root);
        return write_error_json("auth_required", resp_buf, resp_size);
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

    if (strcmp(op, "ota_begin") == 0) {
        const cJSON *bv = cJSON_GetObjectItemCaseSensitive(root, "boardVariant");
        const cJSON *sz = cJSON_GetObjectItemCaseSensitive(root, "size");
        const cJSON *sh = cJSON_GetObjectItemCaseSensitive(root, "sha256");
        if (!cJSON_IsString(bv) || !cJSON_IsNumber(sz) || sz->valuedouble < 1.0 ||
            sz->valuedouble > 16777216.0 || !cJSON_IsString(sh)) {
            cJSON_Delete(root);
            return write_error_json("invalid_field", resp_buf, resp_size);
        }
        char token[OTA_MGR_LOCAL_TOKEN_HEX_LEN + 1U];
        char err[24];
        ota_local_transport_t transport =
            (ota_local_transport_t)dks_ota_local_transport_for_carrier(carrier_is_ble(carrier));
        esp_err_t oerr = ota_mgr_local_begin(transport, bv->valuestring, (size_t)sz->valuedouble,
                                             sh->valuestring, token, sizeof(token),
                                             err, sizeof(err));
        cJSON_Delete(root);
        if (oerr != ESP_OK) {
            return write_error_json(err[0] ? err : "ota_failed", resp_buf, resp_size);
        }
        int n = snprintf(resp_buf, resp_size,
                         "{\"ok\":true,\"uploadToken\":\"%s\",\"maxChunk\":496}", token);
        mbedtls_platform_zeroize(token, sizeof(token));
        return (n > 0 && (size_t)n < resp_size) ? ESP_OK : ESP_ERR_NO_MEM;
    }

    if (strcmp(op, "ota_finish") == 0) {
        cJSON_Delete(root);
        char err[24];
        ota_local_transport_t transport =
            (ota_local_transport_t)dks_ota_local_transport_for_carrier(carrier_is_ble(carrier));
        if (ota_mgr_local_finish(transport, err, sizeof(err)) != ESP_OK) {
            return write_error_json(err[0] ? err : "ota_failed", resp_buf, resp_size);
        }
        int n = snprintf(resp_buf, resp_size, "{\"ok\":true,\"restarting\":true}");
        return (n > 0 && (size_t)n < resp_size) ? ESP_OK : ESP_ERR_NO_MEM;
    }

    if (strcmp(op, "ota_abort") == 0) {
        cJSON_Delete(root);
        ota_local_transport_t transport =
            (ota_local_transport_t)dks_ota_local_transport_for_carrier(carrier_is_ble(carrier));
        ota_mgr_local_abort(transport);
        int n = snprintf(resp_buf, resp_size, "{\"ok\":true}");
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

        prov_configure_ctx_t ctx = {
            .root = root,
            .restart_required = false,
            .gate_reserved = false,
            .err_code = NULL,
        };
        esp_err_t save_err = config_store_update(apply_configure_mutator, &ctx);
        cJSON_Delete(root);

        if (save_err != ESP_OK) {
            if (ctx.gate_reserved) {
                dks_restart_gate_release();
            }
            const char *code = ctx.err_code;
            if (code == NULL) {
                code = (save_err == ESP_ERR_INVALID_STATE) ? "busy" : "save_failed";
            }
            return write_error_json(code, resp_buf, resp_size);
        }

        if (ctx.restart_required) {
            esp_err_t r_err = dks_restart_gate_commit_ms(DKS_RESTART_REASON_CONFIGURE, 1200);
            if (r_err != ESP_OK) {
                return write_error_json("internal_error", resp_buf, resp_size);
            }
        }

        int n = snprintf(resp_buf, resp_size,
                         "{\"ok\":true,\"op\":\"configure\",\"configured\":true,\"restart\":%s}",
                         ctx.restart_required ? "true" : "false");
        return (n > 0 && (size_t)n < resp_size) ? ESP_OK : ESP_ERR_NO_MEM;
    }

    cJSON_Delete(root);
    return write_error_json("unknown_op", resp_buf, resp_size);
}

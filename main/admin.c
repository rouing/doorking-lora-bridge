#include "admin.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "clock_trust.h"
#include "config_store.h"
#include "device_identity.h"
#include "diag.h"
#include "dks_admin_req.h"
#include "dks_at_profile.h"
#include "dks_cfg_validate.h"
#include "dks_ota_policy.h"
#include "dks_radio_state.h"
#include "dks_trial.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "eth_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "log_ring.h"
#include "mbedtls/platform_util.h"
#include "ota_mgr.h"
#include "prov_mgr.h"
#include "radio_txn.h"
#include "restart_gate.h"
#include "sdkconfig.h"
#include "sec2_mgr.h"
#include "usb_serial_host.h"
#include "wifi_mgr.h"
#include "ws_bridge.h"
#include "ws_internal.h"

static const char *TAG = "admin";

#define ADMIN_TASK_STACK_BYTES 8192
#define ADMIN_TASK_PRIO        5

static SemaphoreHandle_t s_admin_mutex = NULL;
static TaskHandle_t s_admin_task = NULL;

/* Bounded take loop: keeps the TWDT fed even under heavy contention. */
static inline void admin_mutex_take(SemaphoreHandle_t m)
{
    while (xSemaphoreTake(m, pdMS_TO_TICKS(5000)) != pdTRUE) {
        (void)esp_task_wdt_reset();
    }
}
static bool s_in_flight = false;
static bool s_req_registered = false;
static char s_req_buf[DKS_ADMIN_MAX_BYTES + 1U];
static size_t s_req_len = 0;

/* Off-stack buffers for the 8 KB dks_admin task (AD-28) */
static char s_resp_buf[DKS_ADMIN_MAX_BYTES + 1U];
static dks_admin_req_t s_req;
static dks_admin_parse_err_t s_parse_err;
static dks_at_txn_result_t s_admin_rct_res;
static char s_logs_buf[DKS_ADMIN_MAX_LOGS_LEN + 1U];
static diag_task_hwm_t s_stacks_buf[32];
static char s_last_radio_result[36];

static int32_t extract_id_best_effort(const char *json, size_t len)
{
    if (!json || len == 0 || len > DKS_ADMIN_MAX_BYTES) {
        return 0;
    }
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) {
        return 0;
    }
    int32_t id = 0;
    const cJSON *id_item = cJSON_GetObjectItemCaseSensitive(root, "id");
    if (id_item && cJSON_IsNumber(id_item)) {
        double d = id_item->valuedouble;
        if (d >= 1.0 && d <= 2147483647.0 && (double)((int32_t)d) == d) {
            id = (int32_t)d;
        }
    }
    cJSON_Delete(root);
    return id;
}

static void send_fast_error(int32_t id, const char *code)
{
    char err_buf[256];
    if (dks_admin_build_error(id, code, NULL, -1, err_buf, sizeof(err_buf))) {
        (void)ws_bridge_send_admin_result(err_buf, strlen(err_buf));
    }
}

static cJSON *create_ok_root(int32_t id)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    if (!cJSON_AddStringToObject(root, "type", "admin_result") ||
        !cJSON_AddNumberToObject(root, "id", (double)id) ||
        !cJSON_AddBoolToObject(root, "ok", 1)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static bool build_error_resp(int32_t id, const char *code, const char *field, int index)
{
    return dks_admin_build_error(id, code, field, index, s_resp_buf, sizeof(s_resp_buf));
}

static bool handle_status_get(int32_t id)
{
    cJSON *root = create_ok_root(id);
    if (!root) {
        return false;
    }

    bridge_config_t cfg;
    eth_status_t eth;
    ws_bridge_status_t ws;
    usb_host_status_t usb;
    diag_heap_info_t heap;
    diag_security_t sec;
    diag_crash_summary_t crash;

    config_store_get(&cfg);
    eth_mgr_get_status(&eth);
    ws_bridge_get_status(&ws);
    usb_serial_host_get_status(&usb);
    diag_heap(&heap);
    diag_security_summary(&sec);
    bool has_crash = diag_get_crash_summary(&crash, true);

    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    char chip_rev[16];
    snprintf(chip_rev, sizeof(chip_rev), "%u.%u",
             (unsigned)(chip_info.revision / 100U),
             (unsigned)(chip_info.revision % 100U));

    cJSON_AddStringToObject(root, "firmware", esp_app_get_description()->version);
    cJSON_AddStringToObject(root, "idf", esp_get_idf_version());
    cJSON_AddStringToObject(root, "boardVariant", CONFIG_DKS_BOARD_VARIANT);
    cJSON_AddStringToObject(root, "chipRev", chip_rev);
    cJSON_AddStringToObject(root, "keySource", sec.key_source);

    cJSON *features = cJSON_AddArrayToObject(root, "features");
    if (features) {
        ws_bridge_populate_features(features);
    }

    cJSON_AddBoolToObject(root, "flashEncryptionEnabled", sec.flash_encryption_enabled ? 1 : 0);
    cJSON_AddBoolToObject(root, "nvsEncrypted", sec.nvs_encrypted ? 1 : 0);
    cJSON_AddNumberToObject(root, "uptimeS", (double)(esp_timer_get_time() / 1000000ULL));
    cJSON_AddStringToObject(root, "resetReason", diag_reset_reason());

    if (has_crash) {
        cJSON *crash_obj = cJSON_AddObjectToObject(root, "crash");
        if (crash_obj) {
            char pc_str[16];
            snprintf(pc_str, sizeof(pc_str), "0x%08" PRIx32, crash.exc_pc);
            cJSON_AddStringToObject(crash_obj, "task", crash.exc_task);
            cJSON_AddStringToObject(crash_obj, "pc", pc_str);
        }
    } else {
        cJSON_AddNullToObject(root, "crash");
    }

    cJSON *heap_obj = cJSON_AddObjectToObject(root, "heap");
    if (heap_obj) {
        cJSON_AddNumberToObject(heap_obj, "internalFree", (double)heap.internal_free_bytes);
        cJSON_AddNumberToObject(heap_obj, "internalMinFree", (double)heap.internal_min_free_bytes);
        cJSON_AddNumberToObject(heap_obj, "psramFree", (double)heap.spiram_free_bytes);
    }

    cJSON *stacks_obj = cJSON_AddObjectToObject(root, "stacks");
    if (stacks_obj) {
        size_t n = diag_stack_report(s_stacks_buf, sizeof(s_stacks_buf) / sizeof(s_stacks_buf[0]));
        for (size_t i = 0; i < n; i++) {
            cJSON_AddNumberToObject(stacks_obj, s_stacks_buf[i].name,
                                    (double)s_stacks_buf[i].high_water_mark_bytes);
        }
    }

    bool is_wifi = false;
    int wifi_rssi = 0;
    ws_link_get_active_link(&is_wifi, &wifi_rssi);

    char ip_str[16] = "";
    char gw_str[16] = "";
    char dns_str[16] = "";
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey(is_wifi ? "WIFI_STA_DEF" : "ETH_DEF");
    if (netif != NULL) {
        esp_netif_ip_info_t ip_info = {0};
        if (esp_netif_get_ip_info(netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
            esp_ip4addr_ntoa(&ip_info.ip, ip_str, sizeof(ip_str));
            esp_ip4addr_ntoa(&ip_info.gw, gw_str, sizeof(gw_str));
        }
        esp_netif_dns_info_t dns_info = {0};
        if (esp_netif_get_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns_info) == ESP_OK &&
            dns_info.ip.type == ESP_IPADDR_TYPE_V4 &&
            dns_info.ip.u_addr.ip4.addr != 0) {
            esp_ip4addr_ntoa(&dns_info.ip.u_addr.ip4, dns_str, sizeof(dns_str));
        }
    }

    cJSON *net_obj = cJSON_AddObjectToObject(root, "network");
    if (net_obj) {
        cJSON_AddStringToObject(net_obj, "link", is_wifi ? "wifi" : "ethernet");
        cJSON_AddBoolToObject(net_obj, "ethLinkUp", eth.link_up ? 1 : 0);
        cJSON_AddStringToObject(net_obj, "ipv4Mode",
                                is_wifi ? "dhcp" : (cfg.eth_use_static ? "static" : "dhcp"));
        cJSON_AddStringToObject(net_obj, "ipv4", ip_str);
        cJSON_AddStringToObject(net_obj, "gateway", gw_str);
        cJSON_AddStringToObject(net_obj, "dns", dns_str);
#ifdef CONFIG_DKS_ENABLE_WIRELESS
        wifi_status_t wifi;
        wifi_mgr_get_status(&wifi);
        cJSON_AddStringToObject(net_obj, "wifiSsid", wifi.sta_ssid);
        cJSON_AddNumberToObject(net_obj, "wifiRssi", (double)wifi.rssi);
#endif
    }

    cJSON *srv_obj = cJSON_AddObjectToObject(root, "server");
    if (srv_obj) {
        cJSON_AddStringToObject(srv_obj, "url", cfg.server_url);
        cJSON_AddStringToObject(srv_obj, "state", ws_bridge_get_server_state());
    }

    cJSON *ser_obj = cJSON_AddObjectToObject(root, "serial");
    if (ser_obj) {
        char vid_str[8] = "";
        char pid_str[8] = "";
        if (usb.connected || usb.vid != 0 || usb.pid != 0) {
            snprintf(vid_str, sizeof(vid_str), "%04x", (unsigned)usb.vid);
            snprintf(pid_str, sizeof(pid_str), "%04x", (unsigned)usb.pid);
        }
        cJSON_AddBoolToObject(ser_obj, "ready", usb.connected ? 1 : 0);
        cJSON_AddNumberToObject(ser_obj, "baud", (double)DKS_FIXED_BAUD_RATE);
        cJSON_AddStringToObject(ser_obj, "usbVid", vid_str);
        cJSON_AddStringToObject(ser_obj, "usbPid", pid_str);
        cJSON_AddNumberToObject(ser_obj, "rxBytes", (double)ws.rx_bytes);
        cJSON_AddNumberToObject(ser_obj, "txBytes", (double)ws.tx_bytes);
        cJSON_AddNumberToObject(ser_obj, "dropped", (double)ws.dropped);
    }

    cJSON *rad_obj = cJSON_AddObjectToObject(root, "radio");
    if (rad_obj) {
        cJSON_AddStringToObject(rad_obj, "state", radio_txn_get_state_str());
        cJSON_AddBoolToObject(rad_obj, "profileVerified",
                              dks_at_profile_validate(dks_at_profile_default()) ? 1 : 0);
        if (s_last_radio_result[0] != '\0') {
            cJSON_AddStringToObject(rad_obj, "lastResult", s_last_radio_result);
        } else {
            cJSON_AddNullToObject(rad_obj, "lastResult");
        }
    }

    cJSON *cfg_obj = cJSON_AddObjectToObject(root, "config");
    if (cfg_obj) {
        cJSON_AddBoolToObject(cfg_obj, "configured", cfg.configured ? 1 : 0);
        cJSON_AddBoolToObject(cfg_obj, "linked", cfg.linked ? 1 : 0);
        cJSON_AddStringToObject(cfg_obj, "lastChange", config_store_get_last_change_str());
    }

    bool floor_set = false;
    int64_t last_srv_time = 0;
    clock_trust_get_status(&floor_set, &last_srv_time);
    cJSON *clk_obj = cJSON_AddObjectToObject(root, "clock");
    if (clk_obj) {
        cJSON_AddBoolToObject(clk_obj, "floorSet", floor_set ? 1 : 0);
        cJSON_AddNumberToObject(clk_obj, "lastServerTimeAt", (double)last_srv_time);
    }

    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
}

static bool handle_config_get(int32_t id)
{
    cJSON *root = create_ok_root(id);
    if (!root) {
        return false;
    }

    bridge_config_t cfg;
    config_store_get(&cfg);

    cJSON_AddStringToObject(root, "hostname", cfg.hostname);
    cJSON_AddBoolToObject(root, "ethUseStatic", cfg.eth_use_static ? 1 : 0);
    cJSON_AddStringToObject(root, "ethIp", cfg.eth_ip);
    cJSON_AddStringToObject(root, "ethNetmask", cfg.eth_netmask);
    cJSON_AddStringToObject(root, "ethGateway", cfg.eth_gateway);
    cJSON_AddStringToObject(root, "ethDns", cfg.eth_dns);
    cJSON_AddStringToObject(root, "serverUrl", cfg.server_url);
    cJSON_AddBoolToObject(root, "configured", cfg.configured ? 1 : 0);
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    cJSON_AddStringToObject(root, "wifiSsid", cfg.wifi_ssid);
    cJSON_AddBoolToObject(root, "wifiPassSet", (cfg.wifi_pass[0] != '\0') ? 1 : 0);
#endif

    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
}

static bool handle_config_set(int32_t id, bool *commit_restart_out)
{
    *commit_restart_out = false;

    if (ota_mgr_is_active()) {
        return build_error_resp(id, "ota_in_progress", NULL, -1);
    }

    dks_restart_action_t act = dks_restart_gate_reserve(DKS_RESTART_COMMAND);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN) {
        return build_error_resp(id, "session_open", NULL, -1);
    }
    if (act != DKS_RESTART_PROCEED) {
        return build_error_resp(id, "busy", NULL, -1);
    }

    bridge_config_t merged;
    config_store_get(&merged);

    bool changed = false;
    if (s_req.has_hostname && strcmp(merged.hostname, s_req.hostname) != 0) {
        snprintf(merged.hostname, sizeof(merged.hostname), "%s", s_req.hostname);
        changed = true;
    }
    if (s_req.has_eth_use_static && merged.eth_use_static != s_req.eth_use_static) {
        merged.eth_use_static = s_req.eth_use_static;
        changed = true;
    }
    if (s_req.has_eth_ip && strcmp(merged.eth_ip, s_req.eth_ip) != 0) {
        snprintf(merged.eth_ip, sizeof(merged.eth_ip), "%s", s_req.eth_ip);
        changed = true;
    }
    if (s_req.has_eth_netmask && strcmp(merged.eth_netmask, s_req.eth_netmask) != 0) {
        snprintf(merged.eth_netmask, sizeof(merged.eth_netmask), "%s", s_req.eth_netmask);
        changed = true;
    }
    if (s_req.has_eth_gateway && strcmp(merged.eth_gateway, s_req.eth_gateway) != 0) {
        snprintf(merged.eth_gateway, sizeof(merged.eth_gateway), "%s", s_req.eth_gateway);
        changed = true;
    }
    if (s_req.has_eth_dns && strcmp(merged.eth_dns, s_req.eth_dns) != 0) {
        snprintf(merged.eth_dns, sizeof(merged.eth_dns), "%s", s_req.eth_dns);
        changed = true;
    }
    if (s_req.has_server_url && strcmp(merged.server_url, s_req.server_url) != 0) {
        snprintf(merged.server_url, sizeof(merged.server_url), "%s", s_req.server_url);
        changed = true;
    }

    if (!changed) {
        dks_restart_gate_release();
        cJSON *root = create_ok_root(id);
        if (!root) {
            return false;
        }
        cJSON_AddBoolToObject(root, "restarting", 0);
        bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
        cJSON_Delete(root);
        return ok;
    }

    if (merged.server_url[0] != '\0' && !config_store_is_host_allowed(merged.server_url)) {
        dks_restart_gate_release();
        return build_error_resp(id, "invalid_field", "serverUrl", -1);
    }

    if (!config_store_validate(&merged)) {
        dks_restart_gate_release();
        const char *bad_field = "ethIp";
        if (merged.eth_use_static && !dks_ipv4_parse(merged.eth_ip, NULL)) {
            bad_field = "ethIp";
        } else if (merged.eth_use_static && !dks_ipv4_parse(merged.eth_netmask, NULL)) {
            bad_field = "ethNetmask";
        } else if (merged.eth_use_static && merged.eth_gateway[0] != '\0' &&
                   !dks_ipv4_parse(merged.eth_gateway, NULL)) {
            bad_field = "ethGateway";
        } else if (merged.eth_use_static && merged.eth_dns[0] != '\0' &&
                   !dks_ipv4_parse(merged.eth_dns, NULL)) {
            bad_field = "ethDns";
        } else if (!config_store_is_host_allowed(merged.server_url)) {
            bad_field = "serverUrl";
        } else {
            bad_field = "hostname";
        }
        return build_error_resp(id, "invalid_field", bad_field, -1);
    }

    esp_err_t trial_err = config_store_begin_trial(&merged);
    if (trial_err != ESP_OK) {
        dks_restart_gate_release();
        if (trial_err == ESP_ERR_INVALID_STATE) {
            return build_error_resp(id, "busy", NULL, -1);
        }
        return build_error_resp(id, "save_failed", NULL, -1);
    }

    cJSON *root = create_ok_root(id);
    if (!root) {
        *commit_restart_out = true;
        return false;
    }
    cJSON_AddBoolToObject(root, "restarting", 1);
    cJSON_AddNumberToObject(root, "trialSeconds", (double)DKS_TRIAL_TIMEOUT_S);
    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    *commit_restart_out = true;
    return ok;
}

static bool append_rct_results_array(cJSON *root, const dks_at_txn_result_t *res)
{
    cJSON *arr = cJSON_AddArrayToObject(root, "results");
    if (!arr) {
        return false;
    }
    for (size_t i = 0; i < res->results_count && i < DKS_AT_MAX_CMDS; i++) {
        cJSON *item = cJSON_CreateObject();
        if (!item) {
            return false;
        }
        cJSON_AddStringToObject(item, "command", res->results[i].cmd);
        cJSON_AddStringToObject(item, "reply", res->results[i].reply);
        cJSON_AddBoolToObject(item, "ok", res->results[i].ok ? 1 : 0);
        cJSON_AddItemToArray(arr, item);
    }
    return true;
}

static bool handle_radio_op(int32_t id, bool is_at)
{
    const char *cmd_ptrs[DKS_ADMIN_MAX_RADIO_CMDS] = {0};
    size_t count = is_at ? s_req.cmd_count : 0U;
    for (size_t i = 0; i < count; i++) {
        cmd_ptrs[i] = s_req.cmds[i];
    }

    dks_rct_err_t rerr = radio_txn_run(
        is_at ? cmd_ptrs : NULL, count, false /* console_mode */, &s_admin_rct_res);

    const char *err_code = (rerr == DKS_RCT_OK) ? "ok" : dks_rct_err_code(rerr);
    snprintf(s_last_radio_result, sizeof(s_last_radio_result), "%s", err_code);

    if (rerr == DKS_RCT_OK) {
        cJSON *root = create_ok_root(id);
        if (!root) {
            return false;
        }
        cJSON_AddBoolToObject(root, "entered", 1);
        if (is_at) {
            (void)append_rct_results_array(root, &s_admin_rct_res);
        }
        cJSON_AddBoolToObject(root, "exitConfirmed", s_admin_rct_res.exit_confirmed ? 1 : 0);
        cJSON_AddStringToObject(root, "radio", dks_radio_state_str(s_admin_rct_res.radio_state));

        bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
        cJSON_Delete(root);
        return ok;
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return false;
    }
    cJSON_AddStringToObject(root, "type", "admin_result");
    cJSON_AddNumberToObject(root, "id", (double)id);
    cJSON_AddBoolToObject(root, "ok", 0);
    cJSON_AddStringToObject(root, "error", err_code);
    if (rerr == DKS_RCT_ERR_COMMAND_REJECTED) {
        cJSON_AddNumberToObject(root, "index", (double)s_admin_rct_res.bad_index);
    }
    cJSON_AddStringToObject(root, "radio", dks_radio_state_str(s_admin_rct_res.radio_state));
    if (s_admin_rct_res.exit_attempted) {
        cJSON_AddBoolToObject(root, "exitConfirmed", s_admin_rct_res.exit_confirmed ? 1 : 0);
    }
    if (is_at && (s_admin_rct_res.results_count > 0 ||
                  s_admin_rct_res.exit_attempted ||
                  rerr == DKS_RCT_ERR_NO_REPLY)) {
        (void)append_rct_results_array(root, &s_admin_rct_res);
    }

    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
}

static dks_e220_cfg_t s_e220_res;

static bool handle_e220_op(int32_t id, bool is_write)
{
    char err[24];
    esp_err_t r = is_write
        ? radio_txn_e220_write(&s_req.e220, s_req.e220_preserve_key, &s_e220_res, err, sizeof(err))
        : radio_txn_e220_read(&s_e220_res, err, sizeof(err));
    mbedtls_platform_zeroize(&s_req.e220, sizeof(s_req.e220));
    if (r != ESP_OK) {
        mbedtls_platform_zeroize(&s_e220_res, sizeof(s_e220_res));
        return build_error_resp(id, err[0] ? err : "internal_error", NULL, -1);
    }

    const dks_e220_cfg_t *c = &s_e220_res;
    cJSON *root = create_ok_root(id);
    if (!root) {
        mbedtls_platform_zeroize(&s_e220_res, sizeof(s_e220_res));
        return false;
    }
    cJSON_AddNumberToObject(root, "address", (double)c->address);
    cJSON_AddNumberToObject(root, "baudIdx", (double)c->baud_idx);
    cJSON_AddNumberToObject(root, "parityIdx", (double)c->parity_idx);
    cJSON_AddNumberToObject(root, "airRateIdx", (double)c->air_rate_idx);
    cJSON_AddNumberToObject(root, "packetSizeIdx", (double)c->packet_size_idx);
    cJSON_AddBoolToObject(root, "channelRssi", c->channel_rssi ? 1 : 0);
    cJSON_AddNumberToObject(root, "powerIdx", (double)c->power_idx);
    cJSON_AddNumberToObject(root, "channel", (double)c->channel);
    cJSON_AddBoolToObject(root, "rssiByte", c->rssi_byte ? 1 : 0);
    cJSON_AddBoolToObject(root, "fixedMode", c->fixed_mode ? 1 : 0);
    cJSON_AddBoolToObject(root, "lbt", c->lbt ? 1 : 0);
    cJSON_AddBoolToObject(root, "worTx", c->wor_tx ? 1 : 0);
    cJSON_AddNumberToObject(root, "worCycleIdx", (double)c->wor_cycle_idx);
    cJSON_AddBoolToObject(root, "keySet", c->key != 0U ? 1 : 0);
    cJSON_AddNumberToObject(root, "verMajor", (double)c->ver_major);
    cJSON_AddNumberToObject(root, "verMinor", (double)c->ver_minor);
    cJSON_AddNumberToObject(root, "bandCode", (double)c->band_code);
    cJSON_AddNumberToObject(root, "capDbm", (double)c->cap_dbm);
    cJSON_AddStringToObject(root, "fwCode", c->fw_code);
    cJSON_AddStringToObject(root, "devType", c->dev_type);
    cJSON_AddNumberToObject(root, "freqKhz",
                            (double)dks_e220_freq_khz(c->band_code, c->dev_type, c->channel));

    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    mbedtls_platform_zeroize(&s_e220_res, sizeof(s_e220_res));
    return ok;
}

static bool handle_restart(int32_t id, bool *commit_restart_out)
{
    *commit_restart_out = false;

    if (ota_mgr_is_active()) {
        return build_error_resp(id, "ota_in_progress", NULL, -1);
    }

    dks_restart_action_t act = dks_restart_gate_reserve(DKS_RESTART_COMMAND);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN) {
        return build_error_resp(id, "session_open", NULL, -1);
    }
    if (act != DKS_RESTART_PROCEED) {
        return build_error_resp(id, "busy", NULL, -1);
    }

    cJSON *root = create_ok_root(id);
    if (!root) {
        *commit_restart_out = true;
        return false;
    }
    cJSON_AddBoolToObject(root, "restarting", 1);
    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    *commit_restart_out = true;
    return ok;
}

static bool handle_logs_get(int32_t id)
{
    uint32_t next = 0;
    bool lost = false;
    size_t read_len = log_ring_read_since(s_req.since, s_logs_buf, s_req.max, &next, &lost);

    /* Cap JSON-escaped text length at 3700 bytes (stopping cleanly at UTF-8 codepoint boundaries)
     * so the full admin_result envelope fits <= 4096 bytes without post-hoc trimming, and adjust
     * `next` so it always equals the exact sequence number after the last byte actually sent. */
    size_t escaped_total = 0U;
    size_t i = 0U;
    while (i < read_len) {
        unsigned char c = (unsigned char)s_logs_buf[i];
        size_t cp_len = 1U;
        size_t esc_len = 1U;

        if (c < 0x80U) {
            if (c == '"' || c == '\\' || c == '\b' || c == '\f' ||
                c == '\n' || c == '\r' || c == '\t') {
                esc_len = 2U;
            } else if (c < 0x20U) {
                esc_len = 6U;
            }
        } else {
            if ((c & 0xE0U) == 0xC0U) {
                cp_len = 2U;
            } else if ((c & 0xF0U) == 0xE0U) {
                cp_len = 3U;
            } else if ((c & 0xF8U) == 0xF0U) {
                cp_len = 4U;
            }
            if (i + cp_len > read_len) {
                cp_len = read_len - i;
            }
            esc_len = cp_len;
        }

        if (escaped_total + esc_len > 3700U) {
            break;
        }
        escaped_total += esc_len;
        i += cp_len;
    }

    if (i < read_len) {
        s_logs_buf[i] = '\0';
        next = (uint32_t)(next - (uint32_t)(read_len - i));
    }

    cJSON *root = create_ok_root(id);
    if (!root) {
        return false;
    }
    cJSON_AddNumberToObject(root, "since", (double)s_req.since);
    cJSON_AddNumberToObject(root, "next", (double)next);
    cJSON_AddBoolToObject(root, "lost", lost ? 1 : 0);
    cJSON_AddStringToObject(root, "text", s_logs_buf);

    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
}

static bool handle_local_auth_grant(int32_t id)
{
    uint64_t now_s = (uint64_t)(esp_timer_get_time() / 1000000ULL);
    if (!sec2_mgr_set_grant(s_req.grant_id, s_req.sec2_salt, s_req.sec2_verifier,
                            now_s + (uint64_t)s_req.ttl_s)) {
        return build_error_resp(id, "invalid_sec2_params", NULL, -1);
    }

    cJSON *root = create_ok_root(id);
    if (!root) {
        return false;
    }
    cJSON_AddStringToObject(root, "grantId", s_req.grant_id);
    cJSON_AddNumberToObject(root, "expiresInS", (double)s_req.ttl_s);
    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
}

static bool handle_local_user_set(int32_t id)
{
    esp_err_t err = config_store_set_local_user(
        s_req.username, s_req.sec2_salt, s_req.sec2_verifier, s_req.generation);
    if (err != ESP_OK) {
        return build_error_resp(id, "save_failed", NULL, -1);
    }

    (void)sec2_mgr_set_local_user(
        s_req.username, s_req.sec2_salt, s_req.sec2_verifier, s_req.generation);
    prov_mgr_on_linked_changed(true);

    cJSON *root = create_ok_root(id);
    if (!root) {
        return false;
    }
    cJSON_AddNumberToObject(root, "generation", (double)s_req.generation);
    cJSON_AddBoolToObject(root, "linked", 1);
    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
}

static bool handle_ota_start(int32_t id)
{
    dks_ota_err_t verr = dks_ota_validate_variant(s_req.ota_board_variant, CONFIG_DKS_BOARD_VARIANT);
    if (verr == DKS_OTA_ERR_INVALID_FIELD) {
        mbedtls_platform_zeroize(s_req.ota_token, sizeof(s_req.ota_token));
        return build_error_resp(id, "invalid_field", "boardVariant", -1);
    }
    if (verr != DKS_OTA_OK) {
        mbedtls_platform_zeroize(s_req.ota_token, sizeof(s_req.ota_token));
        return build_error_resp(id, dks_ota_err_code(verr), NULL, -1);
    }

    const char *invalid_field = NULL;
    dks_ota_err_t err = ota_mgr_start(
        s_req.ota_release_id,
        s_req.ota_version,
        s_req.ota_board_variant,
        s_req.ota_sha256,
        s_req.ota_size,
        s_req.ota_token,
        &invalid_field);
    mbedtls_platform_zeroize(s_req.ota_token, sizeof(s_req.ota_token));

    if (err != DKS_OTA_OK) {
        if (err == DKS_OTA_ERR_INVALID_FIELD) {
            return build_error_resp(id, "invalid_field", invalid_field, -1);
        }
        const char *code = dks_ota_err_code(err);
        return build_error_resp(id, code ? code : "internal_error", NULL, -1);
    }

    cJSON *root = create_ok_root(id);
    if (!root) {
        return false;
    }
    cJSON_AddBoolToObject(root, "accepted", 1);
    cJSON_AddStringToObject(root, "releaseId", s_req.ota_release_id);
    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
}

static bool handle_ota_status(int32_t id)
{
    ota_status_t st;
    ota_mgr_get_status(&st);

    cJSON *root = create_ok_root(id);
    if (!root) {
        return false;
    }
    cJSON_AddStringToObject(root, "state", st.state);
    if (st.has_release) {
        cJSON_AddStringToObject(root, "releaseId", st.release_id);
        cJSON_AddStringToObject(root, "version", st.version);
    }
    cJSON_AddNumberToObject(root, "percent", (double)st.percent);
    cJSON_AddNumberToObject(root, "bytesWritten", (double)st.bytes_written);
    cJSON_AddNumberToObject(root, "totalBytes", (double)st.total_bytes);
    if (st.has_last_result) {
        cJSON *lr = cJSON_AddObjectToObject(root, "lastResult");
        if (lr) {
            cJSON_AddStringToObject(lr, "releaseId", st.last_release_id);
            cJSON_AddBoolToObject(lr, "ok", st.last_ok ? 1 : 0);
            if (!st.last_ok && st.last_error[0] != '\0') {
                cJSON_AddStringToObject(lr, "error", st.last_error);
            }
        }
    }

    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
}

static bool handle_ota_abort(int32_t id)
{
    dks_ota_err_t err = ota_mgr_abort(s_req.has_ota_release_id ? s_req.ota_release_id : NULL);
    if (err != DKS_OTA_OK) {
        const char *code = dks_ota_err_code(err);
        return build_error_resp(id, code ? code : "ota_not_active", NULL, -1);
    }

    cJSON *root = create_ok_root(id);
    if (!root) {
        return false;
    }
    cJSON_AddBoolToObject(root, "aborted", 1);
    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
}

static void admin_task(void *arg)
{
    (void)arg;
    bool wdt_subscribed = (esp_task_wdt_add(NULL) == ESP_OK);

    while (true) {
        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }

        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000)) == 0U) {
            continue;
        }

        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }

        bool commit_restart = false;
        bool built = false;

        if (!dks_admin_parse_request(s_req_buf, s_req_len, &s_req, &s_parse_err)) {
            int32_t err_id = (s_req.id > 0) ? s_req.id : extract_id_best_effort(s_req_buf, s_req_len);
            built = build_error_resp(err_id,
                                     s_parse_err.code[0] ? s_parse_err.code : "invalid_request",
                                     s_parse_err.field[0] ? s_parse_err.field : NULL,
                                     s_parse_err.index);
        } else if (!s_req_registered) {
            built = build_error_resp(s_req.id, "not_registered", NULL, -1);
        } else if (dks_admin_op_requires_no_session(s_req.op) && ws_bridge_is_session_active()) {
            built = build_error_resp(s_req.id, "session_open", NULL, -1);
        } else {
            switch (s_req.op) {
            case DKS_ADMIN_OP_STATUS_GET:
                built = handle_status_get(s_req.id);
                break;
            case DKS_ADMIN_OP_CONFIG_GET:
                built = handle_config_get(s_req.id);
                break;
            case DKS_ADMIN_OP_CONFIG_SET:
                built = handle_config_set(s_req.id, &commit_restart);
                break;
            case DKS_ADMIN_OP_RADIO_AT:
                built = handle_radio_op(s_req.id, true);
                break;
            case DKS_ADMIN_OP_RADIO_RECOVER:
                built = handle_radio_op(s_req.id, false);
                break;
            case DKS_ADMIN_OP_E220_READ:
                built = handle_e220_op(s_req.id, false);
                break;
            case DKS_ADMIN_OP_E220_WRITE:
                built = handle_e220_op(s_req.id, true);
                break;
            case DKS_ADMIN_OP_RESTART:
                built = handle_restart(s_req.id, &commit_restart);
                break;
            case DKS_ADMIN_OP_LOGS_GET:
                built = handle_logs_get(s_req.id);
                break;
            case DKS_ADMIN_OP_LOCAL_AUTH_GRANT:
                built = handle_local_auth_grant(s_req.id);
                break;
            case DKS_ADMIN_OP_LOCAL_USER_SET:
                built = handle_local_user_set(s_req.id);
                break;
            case DKS_ADMIN_OP_OTA_START:
                built = handle_ota_start(s_req.id);
                break;
            case DKS_ADMIN_OP_OTA_STATUS:
                built = handle_ota_status(s_req.id);
                break;
            case DKS_ADMIN_OP_OTA_ABORT:
                built = handle_ota_abort(s_req.id);
                break;
            default:
                built = build_error_resp(s_req.id, "unknown_op", NULL, -1);
                break;
            }
        }

        mbedtls_platform_zeroize(s_req.ota_token, sizeof(s_req.ota_token));
        mbedtls_platform_zeroize(&s_req.e220, sizeof(s_req.e220));

        if (!built) {
            int32_t err_id = (s_req.id > 0) ? s_req.id : extract_id_best_effort(s_req_buf, s_req_len);
            built = build_error_resp(err_id, "internal_error", NULL, -1);
        }

        mbedtls_platform_zeroize(s_req_buf, sizeof(s_req_buf));

        if (built) {
            (void)ws_bridge_send_admin_result(s_resp_buf, strlen(s_resp_buf));
        }

        /* AD-28: clear s_in_flight ONLY AFTER admin_result has been handed to the sender */
        admin_mutex_take(s_admin_mutex);
        s_in_flight = false;
        xSemaphoreGive(s_admin_mutex);

        if (commit_restart) {
            if (dks_restart_gate_commit_ms(DKS_RESTART_REASON_ADMIN_CMD, 500) != ESP_OK) {
                ESP_LOGW(TAG, "dks_restart_gate_commit_ms failed");
            }
        }
    }
}

esp_err_t admin_init(void)
{
    if (s_admin_mutex != NULL) {
        return ESP_OK;
    }

    s_admin_mutex = xSemaphoreCreateMutex();
    if (!s_admin_mutex) {
        return ESP_ERR_NO_MEM;
    }

    s_in_flight = false;
    s_last_radio_result[0] = '\0';

    if (xTaskCreate(admin_task, "dks_admin", ADMIN_TASK_STACK_BYTES, NULL, ADMIN_TASK_PRIO, &s_admin_task) != pdPASS) {
        vSemaphoreDelete(s_admin_mutex);
        s_admin_mutex = NULL;
        s_admin_task = NULL;
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

bool admin_submit(const char *json, size_t len, bool is_registered)
{
    if (!json || !s_admin_mutex || !s_admin_task) {
        return false;
    }

    if (!is_registered) {
        send_fast_error(extract_id_best_effort(json, len), "not_registered");
        return false;
    }

    admin_mutex_take(s_admin_mutex);
    if (s_in_flight) {
        xSemaphoreGive(s_admin_mutex);
        send_fast_error(extract_id_best_effort(json, len), "busy");
        return false;
    }
    if (len == 0 || len > DKS_ADMIN_MAX_BYTES) {
        xSemaphoreGive(s_admin_mutex);
        send_fast_error(extract_id_best_effort(json, len), "invalid_request");
        return false;
    }

    memcpy(s_req_buf, json, len);
    s_req_buf[len] = '\0';
    s_req_len = len;
    s_req_registered = is_registered;
    s_in_flight = true;
    xSemaphoreGive(s_admin_mutex);

    (void)xTaskNotifyGive(s_admin_task);
    return true;
}

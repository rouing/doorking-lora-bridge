#include "admin.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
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
#include "esp_core_dump.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_partition.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "eth_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "log_ring.h"
#include "mbedtls/base64.h"
#include "mbedtls/platform_util.h"
#include "net_watchdog.h"
#include "ota_mgr.h"
#include "prov_mgr.h"
#include "radio_txn.h"
#include "restart_gate.h"
#include "sdkconfig.h"
#include "sec2_mgr.h"
#include "syslog_sink.h"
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
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
static uint8_t s_cd_chunk[DKS_ADMIN_COREDUMP_CHUNK];
static char s_cd_b64[((DKS_ADMIN_COREDUMP_CHUNK + 2U) / 3U) * 4U + 1U];
#endif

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
    /* Do not consume: the core dump stays in flash until pulled/erased via coredump_get. */
    bool has_crash = diag_get_crash_summary(&crash, false);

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

    cJSON_AddBoolToObject(root, "bleActive", prov_mgr_is_ble_active() ? 1 : 0);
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
        cJSON_AddStringToObject(srv_obj, "host", cfg.server_host);
        cJSON_AddStringToObject(srv_obj, "state", ws_bridge_get_server_state());
    }

    cJSON *ser_obj = cJSON_AddObjectToObject(root, "serial");
    if (ser_obj) {
        cJSON_AddBoolToObject(ser_obj, "ready", usb.connected ? 1 : 0);
        cJSON_AddNumberToObject(ser_obj, "baud", (double)DKS_FIXED_BAUD_RATE);
        if (usb.connected) {
            char vid_str[8];
            char pid_str[8];
            snprintf(vid_str, sizeof(vid_str), "%04x", (unsigned)usb.vid);
            snprintf(pid_str, sizeof(pid_str), "%04x", (unsigned)usb.pid);
            cJSON_AddStringToObject(ser_obj, "usbVid", vid_str);
            cJSON_AddStringToObject(ser_obj, "usbPid", pid_str);
        } else {
            cJSON_AddNullToObject(ser_obj, "usbVid");
            cJSON_AddNullToObject(ser_obj, "usbPid");
        }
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
    cJSON_AddStringToObject(root, "serverHost", cfg.server_host);
    cJSON_AddBoolToObject(root, "configured", cfg.configured ? 1 : 0);
    cJSON_AddBoolToObject(root, "mdnsEnabled", cfg.mdns_enabled ? 1 : 0);
    cJSON_AddStringToObject(root, "mdnsHostname", cfg.mdns_hostname);
    cJSON_AddStringToObject(root, "dnsPrimary", cfg.dns_primary);
    cJSON_AddStringToObject(root, "dnsBackup", cfg.dns_backup);
    cJSON_AddNumberToObject(root, "ethPhyMode", (double)cfg.eth_phy_mode);
    cJSON_AddBoolToObject(root, "watchdogEnabled", cfg.net_wdt_enabled ? 1 : 0);
    cJSON_AddNumberToObject(root, "watchdogTimeoutS", (double)cfg.net_wdt_timeout_s);
    cJSON_AddBoolToObject(root, "ntpEnabled", cfg.ntp_enabled ? 1 : 0);
    cJSON_AddStringToObject(root, "ntpServer", cfg.ntp_server);
    cJSON_AddStringToObject(root, "timezone", cfg.timezone);
    cJSON_AddBoolToObject(root, "syslogEnabled", cfg.syslog_enabled ? 1 : 0);
    cJSON_AddStringToObject(root, "syslogHost", cfg.syslog_host);
    cJSON_AddNumberToObject(root, "syslogPort", (double)cfg.syslog_port);
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    cJSON_AddStringToObject(root, "wifiSsid", cfg.wifi_ssid);
    cJSON_AddBoolToObject(root, "wifiPassSet", (cfg.wifi_pass[0] != '\0') ? 1 : 0);
#endif

    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
}

typedef struct {
    bool dns;
    bool phy;
    bool wdt;
    bool ntp;
    bool tz;
    bool syslog;
} live_changes_t;

static esp_err_t mut_apply_live_fields(bridge_config_t *cfg, void *ctx)
{
    const bridge_config_t *src = (const bridge_config_t *)ctx;
    memcpy(cfg->eth_dns, src->eth_dns, sizeof(cfg->eth_dns));
    memcpy(cfg->dns_primary, src->dns_primary, sizeof(cfg->dns_primary));
    memcpy(cfg->dns_backup, src->dns_backup, sizeof(cfg->dns_backup));
    cfg->eth_phy_mode = src->eth_phy_mode;
    cfg->net_wdt_enabled = src->net_wdt_enabled;
    cfg->net_wdt_timeout_s = src->net_wdt_timeout_s;
    cfg->ntp_enabled = src->ntp_enabled;
    memcpy(cfg->ntp_server, src->ntp_server, sizeof(cfg->ntp_server));
    memcpy(cfg->timezone, src->timezone, sizeof(cfg->timezone));
    cfg->syslog_enabled = src->syslog_enabled;
    memcpy(cfg->syslog_host, src->syslog_host, sizeof(cfg->syslog_host));
    cfg->syslog_port = src->syslog_port;
    return ESP_OK;
}

static void apply_live_changes(const bridge_config_t *cfg, const live_changes_t *lc)
{
    if (lc->dns) {
        eth_mgr_apply_dns(cfg);
        wifi_mgr_apply_dns(cfg);
    }
    if (lc->phy) {
        (void)eth_mgr_set_phy_mode(cfg->eth_phy_mode);
    }
    if (lc->wdt) {
        net_watchdog_configure(cfg->net_wdt_enabled,
                               (cfg->net_wdt_timeout_s != 0U) ? cfg->net_wdt_timeout_s
                                                              : NET_WDT_DEFAULT_TIMEOUT_S);
    }
    if (lc->ntp) {
        clock_trust_reconfigure_sntp(cfg->ntp_enabled, cfg->ntp_server);
    }
    if (lc->tz) {
        clock_trust_apply_tz(cfg->timezone[0] ? cfg->timezone : "UTC0");
    }
    if (lc->syslog) {
        syslog_sink_configure(cfg->syslog_enabled, cfg->syslog_host, cfg->syslog_port, cfg->hostname);
    }
}

static bool str_changed(char *dst, size_t cap, const char *src)
{
    if (strcmp(dst, src) == 0) {
        return false;
    }
    snprintf(dst, cap, "%s", src);
    return true;
}

/* Merge request fields into `merged`; returns false (with *bad_field set) for an unresolvable timezone. */
static bool merge_config_set(bridge_config_t *merged, bool *needs_trial, live_changes_t *lc,
                             bool *any_changed, const char **bad_field)
{
    bool trial = false;
    bool live = false;

    if (s_req.has_hostname && str_changed(merged->hostname, sizeof(merged->hostname), s_req.hostname)) {
        trial = true;
    }
    if (s_req.has_mdns_enabled && merged->mdns_enabled != s_req.mdns_enabled) {
        merged->mdns_enabled = s_req.mdns_enabled;
        trial = true;
    }
    if (s_req.has_mdns_hostname &&
        str_changed(merged->mdns_hostname, sizeof(merged->mdns_hostname), s_req.mdns_hostname)) {
        trial = true;
    }
    if (s_req.has_eth_use_static && merged->eth_use_static != s_req.eth_use_static) {
        merged->eth_use_static = s_req.eth_use_static;
        trial = true;
    }
    if (s_req.has_eth_ip && str_changed(merged->eth_ip, sizeof(merged->eth_ip), s_req.eth_ip)) {
        trial = true;
    }
    if (s_req.has_eth_netmask &&
        str_changed(merged->eth_netmask, sizeof(merged->eth_netmask), s_req.eth_netmask)) {
        trial = true;
    }
    if (s_req.has_eth_gateway &&
        str_changed(merged->eth_gateway, sizeof(merged->eth_gateway), s_req.eth_gateway)) {
        trial = true;
    }
    if (s_req.has_server_host &&
        str_changed(merged->server_host, sizeof(merged->server_host), s_req.server_host)) {
        trial = true;
    }

    if (s_req.has_eth_dns && str_changed(merged->eth_dns, sizeof(merged->eth_dns), s_req.eth_dns)) {
        lc->dns = true;
    }
    if (s_req.has_dns_primary &&
        str_changed(merged->dns_primary, sizeof(merged->dns_primary), s_req.dns_primary)) {
        lc->dns = true;
    }
    if (s_req.has_dns_backup &&
        str_changed(merged->dns_backup, sizeof(merged->dns_backup), s_req.dns_backup)) {
        lc->dns = true;
    }
    if (s_req.has_eth_phy_mode && merged->eth_phy_mode != s_req.eth_phy_mode) {
        merged->eth_phy_mode = s_req.eth_phy_mode;
        lc->phy = true;
    }
    if (s_req.has_watchdog_enabled && merged->net_wdt_enabled != s_req.watchdog_enabled) {
        merged->net_wdt_enabled = s_req.watchdog_enabled;
        lc->wdt = true;
    }
    if (s_req.has_watchdog_timeout_s && merged->net_wdt_timeout_s != s_req.watchdog_timeout_s) {
        merged->net_wdt_timeout_s = s_req.watchdog_timeout_s;
        lc->wdt = true;
    }
    if (s_req.has_ntp_enabled && merged->ntp_enabled != s_req.ntp_enabled) {
        merged->ntp_enabled = s_req.ntp_enabled;
        lc->ntp = true;
    }
    if (s_req.has_ntp_server &&
        str_changed(merged->ntp_server, sizeof(merged->ntp_server), s_req.ntp_server)) {
        lc->ntp = true;
    }
    if (s_req.has_timezone) {
        char posix_tz[sizeof(merged->timezone)];
        if (!clock_trust_resolve_tz(s_req.timezone, posix_tz, sizeof(posix_tz))) {
            *bad_field = "timezone";
            return false;
        }
        if (str_changed(merged->timezone, sizeof(merged->timezone), posix_tz)) {
            lc->tz = true;
        }
    }
    if (s_req.has_syslog_enabled && merged->syslog_enabled != s_req.syslog_enabled) {
        merged->syslog_enabled = s_req.syslog_enabled;
        lc->syslog = true;
    }
    if (s_req.has_syslog_host &&
        str_changed(merged->syslog_host, sizeof(merged->syslog_host), s_req.syslog_host)) {
        lc->syslog = true;
    }
    if (s_req.has_syslog_port && merged->syslog_port != s_req.syslog_port) {
        merged->syslog_port = s_req.syslog_port;
        lc->syslog = true;
    }

    live = lc->dns || lc->phy || lc->wdt || lc->ntp || lc->tz || lc->syslog;
    *needs_trial = trial;
    *any_changed = trial || live;
    return true;
}

static const char *config_invalid_field(const bridge_config_t *m)
{
    if (m->mdns_hostname[0] != '\0' && !dks_hostname_valid(m->mdns_hostname)) {
        return "mdnsHostname";
    }
    if (m->dns_primary[0] != '\0' && !dks_ipv4_parse(m->dns_primary, NULL)) {
        return "dnsPrimary";
    }
    if (m->dns_backup[0] != '\0' &&
        (m->dns_primary[0] == '\0' || !dks_ipv4_parse(m->dns_backup, NULL))) {
        return "dnsBackup";
    }
    if (m->syslog_enabled && (m->syslog_host[0] == '\0' || m->syslog_port == 0U)) {
        return "syslogHost";
    }
    if (m->eth_use_static && !dks_ipv4_parse(m->eth_ip, NULL)) {
        return "ethIp";
    }
    if (m->eth_use_static && !dks_ipv4_parse(m->eth_netmask, NULL)) {
        return "ethNetmask";
    }
    if (m->eth_use_static && m->eth_gateway[0] != '\0' && !dks_ipv4_parse(m->eth_gateway, NULL)) {
        return "ethGateway";
    }
    if (m->eth_dns[0] != '\0' && !dks_ipv4_parse(m->eth_dns, NULL)) {
        return "ethDns";
    }
    if (!config_store_is_host_allowed(m->server_host)) {
        return "serverHost";
    }
    if (s_req.has_ntp_server) {
        return "ntpServer";
    }
    if (s_req.has_syslog_host) {
        return "syslogHost";
    }
    if (s_req.has_timezone) {
        return "timezone";
    }
    return "hostname";
}

static bool handle_config_set(int32_t id, bool *commit_restart_out)
{
    *commit_restart_out = false;

    bridge_config_t merged;
    config_store_get(&merged);

    bool needs_trial = false;
    bool any_changed = false;
    live_changes_t lc = {0};
    const char *bad_field = NULL;
    if (!merge_config_set(&merged, &needs_trial, &lc, &any_changed, &bad_field)) {
        return build_error_resp(id, "invalid_field", bad_field, -1);
    }

    if (any_changed) {
        if (merged.server_host[0] != '\0' && !config_store_is_host_allowed(merged.server_host)) {
            return build_error_resp(id, "invalid_field", "serverHost", -1);
        }
        if (!config_store_validate(&merged)) {
            return build_error_resp(id, "invalid_field", config_invalid_field(&merged), -1);
        }
    }

    if (!needs_trial) {
        if (any_changed) {
            esp_err_t err = config_store_update(mut_apply_live_fields, &merged);
            if (err != ESP_OK) {
                return build_error_resp(id, err == ESP_ERR_INVALID_STATE ? "busy" : "save_failed",
                                        NULL, -1);
            }
            apply_live_changes(&merged, &lc);
        }
        cJSON *root = create_ok_root(id);
        if (!root) {
            return false;
        }
        cJSON_AddBoolToObject(root, "applied", 1);
        cJSON_AddBoolToObject(root, "restarting", 0);
        cJSON_AddBoolToObject(root, "trial", 0);
        bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
        cJSON_Delete(root);
        return ok;
    }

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

    esp_err_t trial_err = config_store_begin_trial(&merged);
    if (trial_err != ESP_OK) {
        dks_restart_gate_release();
        if (trial_err == ESP_ERR_INVALID_STATE) {
            return build_error_resp(id, "busy", NULL, -1);
        }
        return build_error_resp(id, "save_failed", NULL, -1);
    }
    apply_live_changes(&merged, &lc);

    cJSON *root = create_ok_root(id);
    if (!root) {
        *commit_restart_out = true;
        return false;
    }
    cJSON_AddBoolToObject(root, "restarting", 1);
    cJSON_AddBoolToObject(root, "trial", 1);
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

static bool handle_ble_set(int32_t id)
{
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    bool actual = prov_mgr_ble_set_enabled(s_req.ble_enabled);
    cJSON *root = create_ok_root(id);
    if (!root) {
        return false;
    }
    cJSON_AddBoolToObject(root, "enabled", actual ? 1 : 0);
    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
#else
    return build_error_resp(id, "unsupported", NULL, -1);
#endif
}

static bool build_rtc_resp(int32_t id)
{
    time_t now = time(NULL);
    struct tm tm_utc;
    char iso[24] = "";
    if (gmtime_r(&now, &tm_utc) != NULL) {
        strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
    }
    bridge_config_t cfg;
    config_store_get(&cfg);

    cJSON *root = create_ok_root(id);
    if (!root) {
        return false;
    }
    cJSON_AddNumberToObject(root, "epoch", (double)now);
    cJSON_AddStringToObject(root, "iso", iso);
    cJSON_AddBoolToObject(root, "sntpSynced", clock_trust_is_sntp_synced() ? 1 : 0);
    cJSON_AddStringToObject(root, "timezone", cfg.timezone);
    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
}

static bool handle_rtc_set(int32_t id)
{
    esp_err_t err = clock_trust_set_manual_utc(s_req.rtc_epoch);
    if (err == ESP_ERR_INVALID_ARG) {
        return build_error_resp(id, "below_floor", "epoch", -1);
    }
    if (err != ESP_OK) {
        return build_error_resp(id, "set_failed", NULL, -1);
    }
    return build_rtc_resp(id);
}

static bool handle_loglevel_set(int32_t id)
{
    static const struct {
        const char *name;
        esp_log_level_t lvl;
    } k_levels[] = {
        { "none", ESP_LOG_NONE },   { "error", ESP_LOG_ERROR }, { "warn", ESP_LOG_WARN },
        { "info", ESP_LOG_INFO },   { "debug", ESP_LOG_DEBUG }, { "verbose", ESP_LOG_VERBOSE },
    };
    for (size_t i = 0; i < sizeof(k_levels) / sizeof(k_levels[0]); i++) {
        if (strcmp(s_req.log_level, k_levels[i].name) == 0) {
            esp_log_level_set(s_req.log_tag, k_levels[i].lvl);
            cJSON *root = create_ok_root(id);
            if (!root) {
                return false;
            }
            cJSON_AddStringToObject(root, "tag", s_req.log_tag);
            cJSON_AddStringToObject(root, "level", s_req.log_level);
            bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
            cJSON_Delete(root);
            return ok;
        }
    }
    return build_error_resp(id, "invalid_field", "level", -1);
}

static bool build_coredump_resp(int32_t id, bool present, uint32_t total, uint32_t offset,
                                const char *b64, bool done, bool erased, bool with_summary)
{
    cJSON *root = create_ok_root(id);
    if (!root) {
        return false;
    }
    cJSON_AddBoolToObject(root, "present", present ? 1 : 0);
    cJSON_AddNumberToObject(root, "totalBytes", (double)total);
    cJSON_AddNumberToObject(root, "offset", (double)offset);
    cJSON_AddStringToObject(root, "b64", b64);
    cJSON_AddBoolToObject(root, "done", done ? 1 : 0);
    if (erased) {
        cJSON_AddBoolToObject(root, "erased", 1);
    }
    diag_crash_summary_t crash;
    if (with_summary && diag_get_crash_summary(&crash, false)) {
        cJSON *sum = cJSON_AddObjectToObject(root, "summary");
        if (sum) {
            char pc_str[16];
            snprintf(pc_str, sizeof(pc_str), "0x%08" PRIx32, crash.exc_pc);
            cJSON_AddStringToObject(sum, "task", crash.exc_task);
            cJSON_AddStringToObject(sum, "pc", pc_str);
        }
    } else {
        cJSON_AddNullToObject(root, "summary");
    }
    /* b64 is the only large field: never trim it (a truncated chunk would corrupt the dump). */
    bool ok = dks_admin_serialize_trimmed(root, s_resp_buf, sizeof(s_resp_buf));
    cJSON_Delete(root);
    return ok;
}

static bool handle_coredump_get(int32_t id)
{
    if (s_req.cd_erase) {
        (void)diag_get_crash_summary(NULL, true); /* drop cached summary */
        (void)esp_core_dump_image_erase();
        return build_coredump_resp(id, false, 0U, 0U, "", true, true, false);
    }

#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    size_t addr = 0U;
    size_t size = 0U;
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    if (part == NULL || esp_core_dump_image_get(&addr, &size) != ESP_OK || size == 0U ||
        addr < part->address || (addr - part->address) + size > part->size) {
        return build_coredump_resp(id, false, 0U, 0U, "", true, false, false);
    }

    uint32_t off = s_req.cd_offset;
    size_t chunk_len = 0U;
    if (off < size) {
        chunk_len = size - off;
        if (chunk_len > s_req.cd_max_bytes) {
            chunk_len = s_req.cd_max_bytes;
        }
    }

    s_cd_b64[0] = '\0';
    if (chunk_len > 0U) {
        esp_err_t rerr = esp_partition_read(part, (addr - part->address) + off, s_cd_chunk, chunk_len);
        if (rerr != ESP_OK) {
            return build_error_resp(id, "read_failed", NULL, -1);
        }
        size_t olen = 0U;
        if (mbedtls_base64_encode((unsigned char *)s_cd_b64, sizeof(s_cd_b64), &olen,
                                  s_cd_chunk, chunk_len) != 0) {
            return build_error_resp(id, "internal_error", NULL, -1);
        }
        s_cd_b64[olen] = '\0';
    }
    return build_coredump_resp(id, true, (uint32_t)size, off, s_cd_b64,
                               ((size_t)off + chunk_len >= size), false, off == 0U);
#else
    return build_coredump_resp(id, false, 0U, 0U, "", true, false, false);
#endif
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
            case DKS_ADMIN_OP_BLE_SET:
                built = handle_ble_set(s_req.id);
                break;
            case DKS_ADMIN_OP_RTC_GET:
                built = build_rtc_resp(s_req.id);
                break;
            case DKS_ADMIN_OP_RTC_SET:
                built = handle_rtc_set(s_req.id);
                break;
            case DKS_ADMIN_OP_LOGLEVEL_SET:
                built = handle_loglevel_set(s_req.id);
                break;
            case DKS_ADMIN_OP_COREDUMP_GET:
                built = handle_coredump_get(s_req.id);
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

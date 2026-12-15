#include "clock_trust.h"

#include <ctype.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "config_store.h"
#include "dks_clock_floor.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "lwip/ip_addr.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

extern int esp_crt_verify_callback(void *buf, mbedtls_x509_crt *crt, int depth, uint32_t *flags);

static const char *TAG = "clock_trust";

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static dks_clock_state_t s_state = {0};
static int64_t s_last_leaf_not_after = 0;
/* Latched on WEBSOCKET_EVENT_CONNECTED so concurrent OTA/console TLS handshakes cannot overwrite it. */
static int64_t s_ws_leaf_not_after = 0;
static int64_t s_last_server_time_at = 0;
static bool s_floor_set = false;
static bool s_sntp_started = false;
static bool s_sntp_synced = false;
static bool s_ntp_enabled = true;
static uint32_t s_sync_count = 0;
static char s_clock_source[12] = "build";
static int64_t s_last_sync_uptime_s = 0;
static char s_configured_server[65] = "pool.ntp.org";

static bool ascii_eq_ci(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

bool clock_trust_resolve_tz(const char *input, char *out_posix, size_t out_cap)
{
    if (!input || !out_posix || out_cap == 0U) {
        return false;
    }

    static const struct {
        const char *alias;
        const char *posix;
    } k_tz_aliases[] = {
        { "UTC",                 "UTC0" },
        { "clear",               "UTC0" },
        { "America/New_York",    "EST5EDT,M3.2.0,M11.1.0" },
        { "EST",                 "EST5EDT,M3.2.0,M11.1.0" },
        { "Eastern",             "EST5EDT,M3.2.0,M11.1.0" },
        { "America/Chicago",     "CST6CDT,M3.2.0,M11.1.0" },
        { "CST",                 "CST6CDT,M3.2.0,M11.1.0" },
        { "Central",             "CST6CDT,M3.2.0,M11.1.0" },
        { "America/Denver",      "MST7MDT,M3.2.0,M11.1.0" },
        { "MST",                 "MST7MDT,M3.2.0,M11.1.0" },
        { "Mountain",            "MST7MDT,M3.2.0,M11.1.0" },
        { "America/Phoenix",     "MST7" },
        { "America/Los_Angeles", "PST8PDT,M3.2.0,M11.1.0" },
        { "PST",                 "PST8PDT,M3.2.0,M11.1.0" },
        { "Pacific",             "PST8PDT,M3.2.0,M11.1.0" },
        { "America/Anchorage",   "AKST9AKDT,M3.2.0,M11.1.0" },
        { "AKST",                "AKST9AKDT,M3.2.0,M11.1.0" },
        { "Pacific/Honolulu",    "HST10" },
        { "HST",                 "HST10" },
    };

    for (size_t i = 0; i < sizeof(k_tz_aliases) / sizeof(k_tz_aliases[0]); i++) {
        if (ascii_eq_ci(input, k_tz_aliases[i].alias)) {
            if (strlen(k_tz_aliases[i].posix) >= out_cap) {
                return false;
            }
            strlcpy(out_posix, k_tz_aliases[i].posix, out_cap);
            return true;
        }
    }

    /* Validate raw POSIX TZ string: 3..64 printable non-whitespace chars, no '/',
     * starts with alpha or '<', contains at least one digit. */
    size_t len = strlen(input);
    if (len < 3U || len > 64U || len >= out_cap) {
        return false;
    }
    if (!isalpha((unsigned char)input[0]) && input[0] != '<') {
        return false;
    }
    bool has_digit = false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)input[i];
        if (c < 0x21U || c > 0x7EU || c == '/') {
            return false;
        }
        if (c >= '0' && c <= '9') {
            has_digit = true;
        }
    }
    if (!has_digit) {
        return false;
    }

    strlcpy(out_posix, input, out_cap);
    return true;
}

void clock_trust_apply_tz(const char *posix_tz)
{
    const char *tz = (posix_tz && posix_tz[0] != '\0') ? posix_tz : "UTC0";
    setenv("TZ", tz, 1);
    tzset();
}

static int dks_crt_verify_cb(void *buf, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    if (flags != NULL) {
        *flags &= ~(uint32_t)(MBEDTLS_X509_BADCERT_FUTURE | MBEDTLS_X509_BADCRL_FUTURE);
    }

    if (depth == 0 && crt != NULL) {
        int64_t not_after = dks_clock_utc_to_epoch(crt->valid_to.year,
                                                   crt->valid_to.mon,
                                                   crt->valid_to.day,
                                                   crt->valid_to.hour,
                                                   crt->valid_to.min,
                                                   crt->valid_to.sec);
        if (not_after > 0) {
            portENTER_CRITICAL(&s_lock);
            s_last_leaf_not_after = not_after;
            portEXIT_CRITICAL(&s_lock);
        }
    }

    return esp_crt_verify_callback(buf, crt, depth, flags);
}

esp_err_t dks_crt_bundle_attach(void *conf)
{
    if (!conf) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&s_lock);
    s_last_leaf_not_after = 0;
    portEXIT_CRITICAL(&s_lock);

    esp_err_t err = esp_crt_bundle_attach(conf);
    if (err != ESP_OK) {
        return err;
    }
    mbedtls_ssl_conf_verify((mbedtls_ssl_config *)conf, dks_crt_verify_cb, NULL);
    return ESP_OK;
}

void clock_trust_boot(void)
{
    int64_t saved = config_store_get_clk_floor();
    portENTER_CRITICAL(&s_lock);
    s_state = (dks_clock_state_t){
        .saved_floor = saved,
        .floor_written = (saved > 0),
        .last_floor_write_uptime_s = 0,
    };
    s_last_leaf_not_after = 0;
    s_ws_leaf_not_after = 0;
    s_last_server_time_at = 0;
    s_floor_set = (saved > 0);
    strlcpy(s_clock_source, (saved > 0) ? "floor" : "build", sizeof(s_clock_source));
    s_sntp_synced = false;
    s_sync_count = 0;
    s_last_sync_uptime_s = 0;
    portEXIT_CRITICAL(&s_lock);

    bridge_config_t cfg;
    config_store_get(&cfg);
    clock_trust_apply_tz(cfg.timezone[0] ? cfg.timezone : "UTC0");

    int64_t boot_s = dks_clock_at_boot((int64_t)DKS_BUILD_EPOCH, saved);
    if (boot_s > 0) {
        struct timeval tv = {
            .tv_sec = (time_t)boot_s,
            .tv_usec = 0,
        };
        (void)settimeofday(&tv, NULL);
    }

    ESP_LOGI(TAG, "Boot clock initialized (epoch=%" PRId64 ", build=%" PRId64 ", floor=%" PRId64 ")",
             boot_s, (int64_t)DKS_BUILD_EPOCH, saved);
}

static void sntp_sync_cb(struct timeval *tv)
{
    int64_t synced_s = (tv != NULL) ? (int64_t)tv->tv_sec : (int64_t)time(NULL);

    portENTER_CRITICAL(&s_lock);
    int64_t saved_floor = s_state.saved_floor;
    portEXIT_CRITICAL(&s_lock);

    int64_t floor_s = dks_clock_at_boot((int64_t)DKS_BUILD_EPOCH, saved_floor);
    if (floor_s > 0 && synced_s < floor_s) {
        struct timeval restore_tv = {
            .tv_sec = (time_t)floor_s,
            .tv_usec = 0,
        };
        (void)settimeofday(&restore_tv, NULL);
        ESP_LOGW(TAG, "SNTP time %" PRId64 " is below clock floor %" PRId64 "; restored floor",
                 synced_s, floor_s);
        return;
    }

    portENTER_CRITICAL(&s_lock);
    s_sntp_synced = true;
    strlcpy(s_clock_source, "ntp", sizeof(s_clock_source));
    s_sync_count++;
    s_last_sync_uptime_s = esp_timer_get_time() / 1000000LL;
    portEXIT_CRITICAL(&s_lock);

    time_t t = (time_t)synced_s;
    struct tm tm_utc;
    char buf[32] = "unknown";
    if (gmtime_r(&t, &tm_utc) != NULL) {
        (void)strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
    }
    ESP_LOGI(TAG, "SNTP time synchronized: %s (epoch=%" PRId64 ")", buf, synced_s);
}

static void start_sntp_with_server(const char *server)
{
    const char *srv = (server && server[0] != '\0') ? server : "pool.ntp.org";

    portENTER_CRITICAL(&s_lock);
    if (s_sntp_started) {
        portEXIT_CRITICAL(&s_lock);
        return;
    }
    strlcpy(s_configured_server, srv, sizeof(s_configured_server));
    s_sntp_started = true;
    portEXIT_CRITICAL(&s_lock);

    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(s_configured_server);
    config.start = true;
    config.server_from_dhcp = true;
    config.renew_servers_after_new_IP = true;
    config.index_of_first_server = 1;
    config.ip_event_to_renew = IP_EVENT_ETH_GOT_IP;
    config.sync_cb = sntp_sync_cb;

    esp_err_t err = esp_netif_sntp_init(&config);
    if (err != ESP_OK) {
        portENTER_CRITICAL(&s_lock);
        s_sntp_started = false;
        portEXIT_CRITICAL(&s_lock);
        ESP_LOGW(TAG, "esp_netif_sntp_init failed: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "SNTP started (DHCP Option 42 + %s)", s_configured_server);
}

void clock_trust_start_sntp(void)
{
    bridge_config_t cfg;
    config_store_get(&cfg);

    portENTER_CRITICAL(&s_lock);
    s_ntp_enabled = cfg.ntp_enabled;
    strlcpy(s_configured_server,
            cfg.ntp_server[0] ? cfg.ntp_server : "pool.ntp.org",
            sizeof(s_configured_server));
    portEXIT_CRITICAL(&s_lock);

    if (!cfg.ntp_enabled) {
        ESP_LOGI(TAG, "SNTP disabled by config");
        return;
    }

    start_sntp_with_server(cfg.ntp_server);
}

void clock_trust_reconfigure_sntp(bool enabled, const char *server)
{
    const char *srv = (server && server[0] != '\0') ? server : "pool.ntp.org";

    portENTER_CRITICAL(&s_lock);
    bool was_started = s_sntp_started;
    s_sntp_started = false;
    s_ntp_enabled = enabled;
    strlcpy(s_configured_server, srv, sizeof(s_configured_server));
    portEXIT_CRITICAL(&s_lock);

    if (was_started) {
        esp_netif_sntp_deinit();
    }

    if (enabled) {
        start_sntp_with_server(srv);
    } else {
        ESP_LOGI(TAG, "SNTP stopped (disabled)");
    }
}

esp_err_t clock_trust_sync_now(uint32_t timeout_ms)
{
    bridge_config_t cfg;
    config_store_get(&cfg);

    portENTER_CRITICAL(&s_lock);
    bool enabled = s_ntp_enabled;
    bool was_started = s_sntp_started;
    s_sntp_started = false;
    portEXIT_CRITICAL(&s_lock);

    if (!enabled) {
        return ESP_ERR_INVALID_STATE;
    }

    if (was_started) {
        esp_netif_sntp_deinit();
    }
    start_sntp_with_server(cfg.ntp_server);

    uint32_t remaining = timeout_ms;
    esp_err_t err = ESP_ERR_TIMEOUT;
    while (remaining > 0U) {
        (void)esp_task_wdt_reset();
        uint32_t step = (remaining > 1000U) ? 1000U : remaining;
        err = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(step));
        if (err == ESP_OK) {
            break;
        }
        remaining -= step;
    }
    return err;
}

void clock_trust_get_ntp_status(clock_trust_ntp_status_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));

    bridge_config_t cfg;
    config_store_get(&cfg);

    portENTER_CRITICAL(&s_lock);
    out->enabled = s_ntp_enabled;
    out->synced = s_sntp_synced;
    out->sync_count = s_sync_count;
    out->last_sync_uptime_s = s_last_sync_uptime_s;
    int64_t saved_floor = s_state.saved_floor;
    bool started = s_sntp_started;
    portEXIT_CRITICAL(&s_lock);

    out->now_epoch = (int64_t)time(NULL);
    out->floor_epoch = dks_clock_at_boot((int64_t)DKS_BUILD_EPOCH, saved_floor);
    strlcpy(out->configured_server,
            cfg.ntp_server[0] ? cfg.ntp_server : "pool.ntp.org",
            sizeof(out->configured_server));

    if (started) {
        for (int i = 0; i < 2; i++) {
            const char *name = esp_sntp_getservername((u8_t)i);
            if (name != NULL && name[0] != '\0') {
                strlcpy(out->active_servers[i], name, sizeof(out->active_servers[i]));
            } else {
                const ip_addr_t *ip = esp_sntp_getserver((u8_t)i);
                if (ip != NULL && !ip_addr_isany(ip)) {
                    ipaddr_ntoa_r(ip, out->active_servers[i], (int)sizeof(out->active_servers[i]));
                }
            }
        }
    }
}

bool clock_trust_is_sntp_synced(void)
{
    portENTER_CRITICAL(&s_lock);
    bool synced = s_sntp_synced;
    portEXIT_CRITICAL(&s_lock);
    return synced;
}

bool clock_trust_on_welcome(int64_t server_time_s)
{
    int64_t now_s = (int64_t)time(NULL);
    int64_t uptime_s = esp_timer_get_time() / 1000000LL;

    portENTER_CRITICAL(&s_lock);
    int64_t leaf_not_after = s_ws_leaf_not_after;
    dks_clock_state_t prev = s_state;
    dks_clock_action_t act = dks_clock_after_welcome(
        &s_state, now_s, uptime_s, server_time_s, leaf_not_after);
    portEXIT_CRITICAL(&s_lock);

    bool synced = false;
    if (act.set_clock) {
        struct timeval tv = {
            .tv_sec = (time_t)act.new_clock_s,
            .tv_usec = 0,
        };
        if (settimeofday(&tv, NULL) == 0) {
            synced = true;
            portENTER_CRITICAL(&s_lock);
            strlcpy(s_clock_source, "server", sizeof(s_clock_source));
            portEXIT_CRITICAL(&s_lock);
            ESP_LOGI(TAG, "System clock stepped to %" PRId64 " (leaf_not_after=%" PRId64 ")",
                     act.new_clock_s, leaf_not_after);
        } else {
            ESP_LOGW(TAG, "settimeofday(%" PRId64 ") failed", act.new_clock_s);
            portENTER_CRITICAL(&s_lock);
            s_state = prev;
            portEXIT_CRITICAL(&s_lock);
            return false;
        }
    } else if (act.at_limit) {
        synced = true;
    }

    if (act.write_floor) {
        esp_err_t err = config_store_set_clk_floor(act.new_floor_s);
        if (err == ESP_OK) {
            portENTER_CRITICAL(&s_lock);
            s_floor_set = (s_state.saved_floor > 0);
            portEXIT_CRITICAL(&s_lock);
            ESP_LOGI(TAG, "Clock floor persisted: %" PRId64, act.new_floor_s);
        } else {
            ESP_LOGW(TAG, "Failed persisting clock floor: %s", esp_err_to_name(err));
            portENTER_CRITICAL(&s_lock);
            s_state.saved_floor = prev.saved_floor;
            s_state.floor_written = prev.floor_written;
            s_state.last_floor_write_uptime_s = prev.last_floor_write_uptime_s;
            s_floor_set = (prev.saved_floor > 0);
            portEXIT_CRITICAL(&s_lock);
        }
    }

    if (server_time_s > 0) {
        portENTER_CRITICAL(&s_lock);
        s_last_server_time_at = server_time_s;
        portEXIT_CRITICAL(&s_lock);
    }

    return synced;
}

void clock_trust_snapshot_ws_expiry(void)
{
    portENTER_CRITICAL(&s_lock);
    s_ws_leaf_not_after = s_last_leaf_not_after;
    portEXIT_CRITICAL(&s_lock);
}

void clock_trust_on_disconnect(void)
{
    portENTER_CRITICAL(&s_lock);
    s_last_leaf_not_after = 0;
    s_ws_leaf_not_after = 0;
    portEXIT_CRITICAL(&s_lock);
}

void clock_trust_get_status(bool *floor_set, int64_t *last_server_time_at)
{
    portENTER_CRITICAL(&s_lock);
    if (floor_set != NULL) {
        *floor_set = s_floor_set;
    }
    if (last_server_time_at != NULL) {
        *last_server_time_at = s_last_server_time_at;
    }
    portEXIT_CRITICAL(&s_lock);
}

const char *clock_trust_get_source(void)
{
    static char snap[sizeof(s_clock_source)];
    portENTER_CRITICAL(&s_lock);
    memcpy(snap, s_clock_source, sizeof(snap));
    portEXIT_CRITICAL(&s_lock);
    return snap;
}

esp_err_t clock_trust_set_manual_utc(int64_t epoch_s)
{
    portENTER_CRITICAL(&s_lock);
    int64_t saved_floor = s_state.saved_floor;
    portEXIT_CRITICAL(&s_lock);

    int64_t floor_s = dks_clock_at_boot((int64_t)DKS_BUILD_EPOCH, saved_floor);
    if (epoch_s < floor_s) {
        return ESP_ERR_INVALID_ARG;
    }
    struct timeval tv = {
        .tv_sec = (time_t)epoch_s,
        .tv_usec = 0,
    };
    if (settimeofday(&tv, NULL) != 0) {
        return ESP_FAIL;
    }
    portENTER_CRITICAL(&s_lock);
    strlcpy(s_clock_source, "manual", sizeof(s_clock_source));
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "Clock manually set to %" PRId64, epoch_s);
    return ESP_OK;
}

#include "clock_trust.h"

#include <inttypes.h>
#include <stddef.h>
#include <sys/time.h>
#include <time.h>
#include "config_store.h"
#include "dks_clock_floor.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

extern int esp_crt_verify_callback(void *buf, mbedtls_x509_crt *crt, int depth, uint32_t *flags);

static const char *TAG = "clock_trust";

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static dks_clock_state_t s_state = {0};
static int64_t s_last_leaf_not_after = 0;
static int64_t s_last_server_time_at = 0;
static bool s_floor_set = false;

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
    s_last_server_time_at = 0;
    s_floor_set = (saved > 0);
    portEXIT_CRITICAL(&s_lock);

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

bool clock_trust_on_welcome(int64_t server_time_s)
{
    int64_t now_s = (int64_t)time(NULL);
    int64_t uptime_s = esp_timer_get_time() / 1000000LL;

    portENTER_CRITICAL(&s_lock);
    int64_t leaf_not_after = s_last_leaf_not_after;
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
            ESP_LOGI(TAG, "System clock stepped to %" PRId64 " (leaf_not_after=%" PRId64 ")",
                     act.new_clock_s, leaf_not_after);
        } else {
            ESP_LOGW(TAG, "settimeofday(%" PRId64 ") failed", act.new_clock_s);
            portENTER_CRITICAL(&s_lock);
            s_state = prev;
            portEXIT_CRITICAL(&s_lock);
            return false;
        }
    } else if (leaf_not_after > DKS_CLOCK_CERT_MARGIN_S &&
               leaf_not_after > now_s &&
               now_s >= 0 &&
               uptime_s >= 0) {
        int64_t cert_cap = leaf_not_after - DKS_CLOCK_CERT_MARGIN_S;
        int64_t max_step_s = (now_s <= INT64_MAX - DKS_CLOCK_MAX_STEP_S)
                                 ? (now_s + DKS_CLOCK_MAX_STEP_S)
                                 : INT64_MAX;
        int64_t limit = server_time_s;
        if (max_step_s < limit) {
            limit = max_step_s;
        }
        if (cert_cap < limit) {
            limit = cert_cap;
        }
        if (now_s >= limit) {
            synced = true;
        }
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

void clock_trust_on_disconnect(void)
{
    portENTER_CRITICAL(&s_lock);
    s_last_leaf_not_after = 0;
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

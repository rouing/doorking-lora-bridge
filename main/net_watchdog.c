#include "net_watchdog.h"

#include <inttypes.h>
#include <stddef.h>
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "restart_gate.h"

static const char *TAG = "net_watchdog";

#define NET_WDT_RTC_MAGIC 0x444B5754U /* "DKWT" */

typedef struct {
    uint32_t magic;
    uint8_t reboots;
    uint8_t reserved[3];
} net_wdt_rtc_record_t;
_Static_assert(sizeof(net_wdt_rtc_record_t) == 8U, "net_wdt_rtc_record_t RTC layout changed");

static RTC_NOINIT_ATTR net_wdt_rtc_record_t s_rtc_wdt;

static portMUX_TYPE s_wdt_spinlock = portMUX_INITIALIZER_UNLOCKED;
static bool s_initialized = false;
static bool s_enabled = true;
static uint32_t s_timeout_s = NET_WDT_DEFAULT_TIMEOUT_S;
static int64_t s_unhealthy_since_us = 0;
static bool s_unhealthy = false;
static bool s_reboot_pending = false;
static bool s_capped_logged = false;

static uint32_t clamp_timeout_s(uint32_t timeout_s)
{
    if (timeout_s == 0U) {
        return NET_WDT_DEFAULT_TIMEOUT_S;
    }
    if (timeout_s < NET_WDT_MIN_TIMEOUT_S) {
        return NET_WDT_MIN_TIMEOUT_S;
    }
    if (timeout_s > NET_WDT_MAX_TIMEOUT_S) {
        return NET_WDT_MAX_TIMEOUT_S;
    }
    return timeout_s;
}

static void rtc_ensure_valid_locked(void)
{
    if (s_rtc_wdt.magic != NET_WDT_RTC_MAGIC || s_rtc_wdt.reboots > NET_WDT_MAX_REBOOTS) {
        s_rtc_wdt.magic = NET_WDT_RTC_MAGIC;
        s_rtc_wdt.reboots = 0U;
        s_rtc_wdt.reserved[0] = 0U;
        s_rtc_wdt.reserved[1] = 0U;
        s_rtc_wdt.reserved[2] = 0U;
    }
}

void net_watchdog_init(bool enabled, uint32_t timeout_s)
{
    bool is_por = (esp_reset_reason() == ESP_RST_POWERON);
    uint8_t reboots = 0U;
    uint32_t clamped = clamp_timeout_s(timeout_s);

    portENTER_CRITICAL(&s_wdt_spinlock);
    if (is_por || s_rtc_wdt.magic != NET_WDT_RTC_MAGIC || s_rtc_wdt.reboots > NET_WDT_MAX_REBOOTS) {
        s_rtc_wdt.magic = NET_WDT_RTC_MAGIC;
        s_rtc_wdt.reboots = 0U;
        s_rtc_wdt.reserved[0] = 0U;
        s_rtc_wdt.reserved[1] = 0U;
        s_rtc_wdt.reserved[2] = 0U;
    }
    reboots = s_rtc_wdt.reboots;
    s_enabled = enabled;
    s_timeout_s = clamped;
    s_unhealthy_since_us = 0;
    s_unhealthy = false;
    s_reboot_pending = false;
    s_capped_logged = (reboots >= NET_WDT_MAX_REBOOTS);
    s_initialized = true;
    portEXIT_CRITICAL(&s_wdt_spinlock);

    ESP_LOGI(TAG, "Initialized (enabled=%s, timeout=%" PRIu32 "s, rtc_reboots=%u/%u%s)",
             enabled ? "yes" : "no",
             clamped,
             (unsigned)reboots,
             (unsigned)NET_WDT_MAX_REBOOTS,
             (reboots >= NET_WDT_MAX_REBOOTS) ? ", CAPPED" : "");
}

void net_watchdog_configure(bool enabled, uint32_t timeout_s)
{
    uint32_t clamped = clamp_timeout_s(timeout_s);

    portENTER_CRITICAL(&s_wdt_spinlock);
    rtc_ensure_valid_locked();
    s_enabled = enabled;
    s_timeout_s = clamped;
    if (!enabled) {
        s_unhealthy_since_us = 0;
        s_unhealthy = false;
    }
    portEXIT_CRITICAL(&s_wdt_spinlock);

    ESP_LOGI(TAG, "Reconfigured (enabled=%s, timeout=%" PRIu32 "s)",
             enabled ? "yes" : "no", clamped);
}

void net_watchdog_note_healthy(void)
{
    uint8_t prev_reboots = 0U;

    portENTER_CRITICAL(&s_wdt_spinlock);
    rtc_ensure_valid_locked();
    prev_reboots = s_rtc_wdt.reboots;
    s_rtc_wdt.reboots = 0U;
    s_unhealthy_since_us = 0;
    s_unhealthy = false;
    s_capped_logged = false;
    portEXIT_CRITICAL(&s_wdt_spinlock);

    if (prev_reboots > 0U) {
        ESP_LOGI(TAG, "Connectivity healthy; cleared RTC watchdog reboot counter (was %u/%u)",
                 (unsigned)prev_reboots, (unsigned)NET_WDT_MAX_REBOOTS);
    }
}

void net_watchdog_reset_counter(void)
{
    uint8_t prev_reboots = 0U;

    portENTER_CRITICAL(&s_wdt_spinlock);
    rtc_ensure_valid_locked();
    prev_reboots = s_rtc_wdt.reboots;
    s_rtc_wdt.reboots = 0U;
    s_unhealthy_since_us = 0;
    s_unhealthy = false;
    s_capped_logged = false;
    portEXIT_CRITICAL(&s_wdt_spinlock);

    ESP_LOGI(TAG, "Watchdog counter reset (was %u/%u)",
             (unsigned)prev_reboots, (unsigned)NET_WDT_MAX_REBOOTS);
}

void net_watchdog_tick(bool link_up, bool has_ip, bool ws_connected, bool server_configured)
{
    const bool stuck_dhcp = (link_up && !has_ip);
    const bool server_down = (server_configured && !ws_connected);
    const bool unhealthy_now = (stuck_dhcp || server_down);
    const int64_t now_us = esp_timer_get_time();

    bool should_trigger = false;
    bool log_capped = false;
    uint32_t unhealthy_s = 0U;
    uint32_t timeout_s = 0U;
    uint8_t reboots = 0U;

    portENTER_CRITICAL(&s_wdt_spinlock);
    if (!s_initialized) {
        rtc_ensure_valid_locked();
        s_initialized = true;
    }

    if (!s_enabled || s_reboot_pending) {
        if (!s_enabled) {
            s_unhealthy_since_us = 0;
            s_unhealthy = false;
        }
        portEXIT_CRITICAL(&s_wdt_spinlock);
        return;
    }

    if (!unhealthy_now) {
        s_unhealthy_since_us = 0;
        s_unhealthy = false;
        portEXIT_CRITICAL(&s_wdt_spinlock);
        return;
    }

    if (!s_unhealthy || s_unhealthy_since_us == 0) {
        s_unhealthy = true;
        s_unhealthy_since_us = now_us;
    }

    int64_t elapsed_us = now_us - s_unhealthy_since_us;
    if (elapsed_us < 0) {
        elapsed_us = 0;
    }
    unhealthy_s = (uint32_t)(elapsed_us / 1000000LL);
    timeout_s = s_timeout_s;
    reboots = s_rtc_wdt.reboots;

    if (unhealthy_s >= timeout_s) {
        if (reboots >= NET_WDT_MAX_REBOOTS) {
            if (!s_capped_logged) {
                s_capped_logged = true;
                log_capped = true;
            }
        } else {
            should_trigger = true;
        }
    }
    portEXIT_CRITICAL(&s_wdt_spinlock);

    if (log_capped) {
        ESP_LOGW(TAG, "Network unhealthy for %" PRIu32 "s, but watchdog is CAPPED (%u/%u consecutive reboots); suppressing reboot",
                 unhealthy_s, (unsigned)reboots, (unsigned)NET_WDT_MAX_REBOOTS);
        return;
    }

    if (!should_trigger) {
        return;
    }

    dks_restart_action_t act = dks_restart_gate_reserve(DKS_RESTART_TIMER);
    if (act != DKS_RESTART_PROCEED) {
        if (act == DKS_RESTART_WAIT_RCT) {
            /* Do not hold s_restart_pending while an active session or RCT is running; retry next tick. */
            dks_restart_gate_release();
        }
        return;
    }

    uint8_t new_reboots = 0U;
    portENTER_CRITICAL(&s_wdt_spinlock);
    rtc_ensure_valid_locked();
    if (s_rtc_wdt.reboots >= NET_WDT_MAX_REBOOTS) {
        s_capped_logged = true;
        portEXIT_CRITICAL(&s_wdt_spinlock);
        dks_restart_gate_release();
        return;
    }
    s_rtc_wdt.reboots++;
    new_reboots = s_rtc_wdt.reboots;
    s_reboot_pending = true;
    portEXIT_CRITICAL(&s_wdt_spinlock);

    ESP_LOGW(TAG,
             "Network watchdog triggering reboot %u/%u after %" PRIu32 "s unhealthy "
             "(link_up=%d, has_ip=%d, ws_connected=%d, server_configured=%d)",
             (unsigned)new_reboots,
             (unsigned)NET_WDT_MAX_REBOOTS,
             unhealthy_s,
             link_up ? 1 : 0,
             has_ip ? 1 : 0,
             ws_connected ? 1 : 0,
             server_configured ? 1 : 0);

    esp_err_t err = dks_restart_gate_commit_ms(DKS_RESTART_REASON_AUTO_RECOVERY, 2000U);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "dks_restart_gate_commit_ms failed (%s); rolling back reboot count",
                 esp_err_to_name(err));
        portENTER_CRITICAL(&s_wdt_spinlock);
        if (s_rtc_wdt.reboots > 0U) {
            s_rtc_wdt.reboots--;
        }
        s_reboot_pending = false;
        portEXIT_CRITICAL(&s_wdt_spinlock);
    }
}

void net_watchdog_get_status(net_watchdog_status_t *out)
{
    if (out == NULL) {
        return;
    }

    const int64_t now_us = esp_timer_get_time();

    portENTER_CRITICAL(&s_wdt_spinlock);
    rtc_ensure_valid_locked();
    out->enabled = s_enabled;
    out->timeout_s = s_timeout_s;
    out->reboots = s_rtc_wdt.reboots;
    out->max_reboots = NET_WDT_MAX_REBOOTS;
    out->tripped_capped = (s_rtc_wdt.reboots >= NET_WDT_MAX_REBOOTS);
    out->reboot_pending = s_reboot_pending;
    out->unhealthy = s_unhealthy;
    if (s_enabled && s_unhealthy && s_unhealthy_since_us > 0) {
        int64_t elapsed_us = now_us - s_unhealthy_since_us;
        out->unhealthy_s = (elapsed_us > 0) ? (uint32_t)(elapsed_us / 1000000LL) : 0U;
    } else {
        out->unhealthy_s = 0U;
    }
    portEXIT_CRITICAL(&s_wdt_spinlock);
}

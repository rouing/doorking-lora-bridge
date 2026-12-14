#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NET_WDT_MAX_REBOOTS       2U
#define NET_WDT_DEFAULT_TIMEOUT_S 600U
#define NET_WDT_MIN_TIMEOUT_S     120U
#define NET_WDT_MAX_TIMEOUT_S     3600U

typedef struct {
    bool enabled;
    uint32_t timeout_s;
    uint32_t unhealthy_s;
    uint8_t reboots;
    uint8_t max_reboots;
    bool tripped_capped;
    bool reboot_pending;
    bool unhealthy;
} net_watchdog_status_t;

/**
 * Initialize the bounded network watchdog.
 *
 * Initializes/validates the RTC_NOINIT_ATTR reboot counter (cleared on
 * ESP_RST_POWERON or magic mismatch) and applies initial config.
 * timeout_s == 0 selects NET_WDT_DEFAULT_TIMEOUT_S; non-zero values are
 * clamped to [NET_WDT_MIN_TIMEOUT_S, NET_WDT_MAX_TIMEOUT_S].
 */
void net_watchdog_init(bool enabled, uint32_t timeout_s);

/**
 * Live-reconfigure watchdog enable state and timeout_s.
 * Disabling clears the current unhealthy timer.
 */
void net_watchdog_configure(bool enabled, uint32_t timeout_s);

/**
 * Notify the watchdog that end-to-end connectivity is healthy (e.g. WS welcome).
 * Resets the unhealthy timer and clears the RTC consecutive-reboot counter.
 */
void net_watchdog_note_healthy(void);

/**
 * Periodic supervisor tick (recommended every 1-5 s).
 *
 * Tracks unhealthy duration when:
 *   - (link_up && !has_ip), OR
 *   - (server_configured && !ws_connected)
 *
 * If unhealthy duration reaches timeout_s and consecutive reboots < NET_WDT_MAX_REBOOTS,
 * reserves the restart gate with DKS_RESTART_TIMER (never interrupting an active
 * session or RCT), increments the RTC reboot counter, and commits a 2000 ms
 * DKS_RESTART_REASON_AUTO_RECOVERY restart.
 */
void net_watchdog_tick(bool link_up, bool has_ip, bool ws_connected, bool server_configured);

/**
 * Snapshot current watchdog state.
 */
void net_watchdog_get_status(net_watchdog_status_t *out);

/**
 * Reset the RTC consecutive-reboot counter (unlatches tripped_capped) and
 * clear the unhealthy timer.
 */
void net_watchdog_reset_counter(void);

#ifdef __cplusplus
}
#endif

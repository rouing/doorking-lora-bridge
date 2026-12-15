#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool enabled;
    bool synced;
    uint32_t sync_count;
    int64_t last_sync_uptime_s;
    int64_t now_epoch;
    int64_t floor_epoch;
    char configured_server[65];
    char active_servers[2][65];
} clock_trust_ntp_status_t;

esp_err_t dks_crt_bundle_attach(void *conf);
void clock_trust_boot(void);
void clock_trust_start_sntp(void);
void clock_trust_reconfigure_sntp(bool enabled, const char *server);
esp_err_t clock_trust_sync_now(uint32_t timeout_ms);
void clock_trust_get_ntp_status(clock_trust_ntp_status_t *out);
bool clock_trust_resolve_tz(const char *input, char *out_posix, size_t out_cap);
void clock_trust_apply_tz(const char *posix_tz);
bool clock_trust_is_sntp_synced(void);
bool clock_trust_on_welcome(int64_t server_time_s);
void clock_trust_on_disconnect(void);
/** Latch the just-handshaken WebSocket leaf expiry (call on WEBSOCKET_EVENT_CONNECTED). */
void clock_trust_snapshot_ws_expiry(void);
void clock_trust_get_status(bool *floor_set, int64_t *last_server_time_at);

/** Clock source label: "build", "floor", "ntp", "server", or "manual". */
const char *clock_trust_get_source(void);

/**
 * Manually set UTC. Refuses epoch_s below the clock floor
 * (max(build epoch, persisted floor)) with ESP_ERR_INVALID_ARG.
 */
esp_err_t clock_trust_set_manual_utc(int64_t epoch_s);

#ifdef __cplusplus
}
#endif

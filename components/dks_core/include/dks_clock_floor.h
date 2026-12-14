#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_CLOCK_MAX_STEP_S     (7LL * 86400LL)
#define DKS_CLOCK_MIN_INTERVAL_S 86400LL
#define DKS_CLOCK_CERT_MARGIN_S  86400LL

typedef struct {
    bool step_made;
    int64_t last_step_uptime_s;
    bool floor_written;
    int64_t last_floor_write_uptime_s;
    int64_t saved_floor;
} dks_clock_state_t;

typedef struct {
    bool set_clock;
    int64_t new_clock_s;
    bool write_floor;
    int64_t new_floor_s;
    bool at_limit;
} dks_clock_action_t;

int64_t dks_clock_at_boot(int64_t build_epoch, int64_t saved_floor);
int64_t dks_clock_utc_to_epoch(int year, int mon, int day, int hour, int min, int sec);
dks_clock_action_t dks_clock_after_welcome(dks_clock_state_t *st,
                                           int64_t now_s,
                                           int64_t uptime_s,
                                           int64_t server_time_s,
                                           int64_t leaf_not_after_s);

#ifdef __cplusplus
}
#endif

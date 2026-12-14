#include "dks_clock_floor.h"

int64_t dks_clock_at_boot(int64_t build_epoch, int64_t saved_floor)
{
    int64_t b = (build_epoch > 0) ? build_epoch : 0;
    int64_t f = (saved_floor > 0) ? saved_floor : 0;
    return (b >= f) ? b : f;
}

int64_t dks_clock_utc_to_epoch(int year, int mon, int day, int hour, int min, int sec)
{
    if (year < 1970 || mon < 1 || mon > 12 || day < 1 ||
        hour < 0 || hour > 23 || min < 0 || min > 59 || sec < 0 || sec > 60) {
        return -1;
    }

    static const int k_days_in_month[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    int max_day = k_days_in_month[mon - 1];
    if (mon == 2 && (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))) {
        max_day = 29;
    }
    if (day > max_day) {
        return -1;
    }

    int y = year - (mon <= 2 ? 1 : 0);
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153U * (unsigned)(mon + (mon > 2 ? -3 : 9)) + 2U) / 5U + (unsigned)day - 1U;
    unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    int64_t days = (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
    return days * 86400LL + (int64_t)hour * 3600LL + (int64_t)min * 60LL + (int64_t)sec;
}

dks_clock_action_t dks_clock_after_welcome(dks_clock_state_t *st,
                                           int64_t now_s,
                                           int64_t uptime_s,
                                           int64_t server_time_s,
                                           int64_t leaf_not_after_s)
{
    dks_clock_action_t act = {0};

    if (!st || now_s < 0 || uptime_s < 0 ||
        leaf_not_after_s <= DKS_CLOCK_CERT_MARGIN_S ||
        leaf_not_after_s <= now_s) {
        return act;
    }

    int64_t cert_cap = leaf_not_after_s - DKS_CLOCK_CERT_MARGIN_S;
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
    act.at_limit = (now_s >= limit);

    int64_t effective_now = now_s;
    if (limit > now_s &&
        (!st->step_made || (uptime_s - st->last_step_uptime_s) >= DKS_CLOCK_MIN_INTERVAL_S)) {
        act.set_clock = true;
        act.new_clock_s = limit;
        st->step_made = true;
        st->last_step_uptime_s = uptime_s;
        effective_now = limit;
    }

    /*
     * On the initial floor write (!st->floor_written, e.g. fresh device with saved_floor <= 0),
     * record only the pre-step baseline min(now_s, cert_cap) so rapid reboot loops cannot
     * ratchet clk_floor forward before 24 h of real uptime elapses.
     */
    int64_t base_for_floor = (!st->floor_written) ? now_s : effective_now;
    int64_t floor_cand = (base_for_floor < cert_cap) ? base_for_floor : cert_cap;
    if ((!st->floor_written || (uptime_s - st->last_floor_write_uptime_s) >= DKS_CLOCK_MIN_INTERVAL_S) &&
        floor_cand > st->saved_floor) {
        act.write_floor = true;
        act.new_floor_s = floor_cand;
        st->saved_floor = floor_cand;
        st->floor_written = true;
        st->last_floor_write_uptime_s = uptime_s;
    }

    return act;
}

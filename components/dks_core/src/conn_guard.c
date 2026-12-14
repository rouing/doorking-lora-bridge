#include "dks_conn_guard.h"

#include <string.h>

void dks_conn_guard_reset(dks_conn_guard_t *g)
{
    if (!g) {
        return;
    }
    memset(g, 0, sizeof(*g));
}

bool dks_conn_guard_on_challenge(dks_conn_guard_t *g)
{
    if (!g || g->challenge_seen) {
        return false;
    }
    g->challenge_seen = true;
    return true;
}

void dks_conn_guard_on_auth_sent(dks_conn_guard_t *g)
{
    if (!g) {
        return;
    }
    g->auth_sent = true;
}

bool dks_conn_guard_on_welcome(dks_conn_guard_t *g)
{
    if (!g || !g->auth_sent) {
        return false;
    }
    g->welcome_seen = true;
    return true;
}

bool dks_conn_guard_can_send_app_msg(const dks_conn_guard_t *g)
{
    return g != NULL && g->welcome_seen;
}

bool dks_conn_guard_can_sync_clock(const dks_conn_guard_t *g)
{
    return g != NULL && g->welcome_seen;
}

bool dks_button_press_is_fresh(int64_t press_us, int64_t now_us)
{
    return press_us > 0 && now_us >= press_us && (now_us - press_us) <= DKS_BUTTON_PRESS_TTL_US;
}

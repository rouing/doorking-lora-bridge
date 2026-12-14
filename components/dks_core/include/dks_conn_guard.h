#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_BUTTON_PRESS_TTL_US 120000000LL

typedef struct {
    bool challenge_seen;
    bool auth_sent;
    bool welcome_seen;
} dks_conn_guard_t;

void dks_conn_guard_reset(dks_conn_guard_t *g);

/* Returns true only on the first challenge of a connection. */
bool dks_conn_guard_on_challenge(dks_conn_guard_t *g);

void dks_conn_guard_on_auth_sent(dks_conn_guard_t *g);

/* Returns true only if auth_sent is true; ignores welcome otherwise (DC-5, S-13). */
bool dks_conn_guard_on_welcome(dks_conn_guard_t *g);

bool dks_conn_guard_can_send_app_msg(const dks_conn_guard_t *g);
bool dks_conn_guard_can_sync_clock(const dks_conn_guard_t *g);

/* Returns true iff press_us > 0, now_us >= press_us, and elapsed <= 120s. */
bool dks_button_press_is_fresh(int64_t press_us, int64_t now_us);

#ifdef __cplusplus
}
#endif

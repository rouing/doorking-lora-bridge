#include "dks_trigger_scan.h"

#include <string.h>

void dks_trigger_reset(dks_trigger_scan_t *state)
{
    if (!state) {
        return;
    }
    memset(state, 0, sizeof(*state));
}

bool dks_trigger_feed(dks_trigger_scan_t *state, const uint8_t *data, size_t len)
{
    static const uint8_t k_at_seq[5] = { 0x2B, 0x2B, 0x2B, 0x0D, 0x0A };

    if (!state || !data || len == 0) {
        return false;
    }

    bool matched = false;
    for (size_t i = 0; i < len; i++) {
        if (state->len < 5U) {
            state->win[state->len++] = data[i];
        } else {
            memmove(state->win, state->win + 1, 4);
            state->win[4] = data[i];
        }
        if (state->len == 5U && memcmp(state->win, k_at_seq, 5) == 0) {
            matched = true;
        }
    }
    return matched;
}

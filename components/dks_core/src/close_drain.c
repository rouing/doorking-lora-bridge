#include "dks_close_drain.h"

#include <string.h>

void dks_close_drain_init(dks_close_drain_t *d)
{
    if (!d) {
        return;
    }
    memset(d, 0, sizeof(*d));
}

void dks_close_drain_start(dks_close_drain_t *d, int64_t now_us)
{
    if (!d) {
        return;
    }
    d->active = true;
    d->timed_out = false;
    d->deadline_us = now_us + DKS_CLOSE_DRAIN_TIMEOUT_US;
}

bool dks_close_drain_should_drop(dks_close_drain_t *d, int64_t now_us, bool write_timed_out)
{
    if (!d || !d->active) {
        return false;
    }
    if (d->timed_out || write_timed_out || now_us >= d->deadline_us) {
        d->timed_out = true;
        return true;
    }
    return false;
}

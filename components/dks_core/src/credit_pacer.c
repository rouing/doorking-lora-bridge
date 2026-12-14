#include "dks_credit_pacer.h"

#include <string.h>

void dks_credit_pacer_init(dks_credit_pacer_t *p)
{
    if (!p) {
        return;
    }
    memset(p, 0, sizeof(*p));
    p->next_due_us = INT64_MAX;
}

void dks_credit_pacer_on_session_open(dks_credit_pacer_t *p, uint32_t session_id, int64_t now_us)
{
    if (!p) {
        return;
    }
    p->active = true;
    p->pending = false;
    p->session_id = session_id;
    p->last_written = 0;
    p->last_sent_us = now_us;
    p->next_due_us = INT64_MAX;
}

void dks_credit_pacer_on_session_close(dks_credit_pacer_t *p)
{
    dks_credit_pacer_init(p);
}

void dks_credit_pacer_on_write(dks_credit_pacer_t *p,
                               uint32_t session_id,
                               uint32_t total_written,
                               size_t remaining_bytes,
                               int64_t now_us)
{
    if (!p || !p->active) {
        return;
    }
    p->session_id = session_id;
    p->last_written = total_written;
    p->pending = true;

    int64_t due_us;
    if (remaining_bytes == 0U) {
        if (p->last_sent_us == 0 || (now_us - p->last_sent_us) >= DKS_CREDIT_MIN_GAP_US) {
            due_us = now_us;
        } else {
            due_us = p->last_sent_us + DKS_CREDIT_MIN_GAP_US;
        }
    } else {
        if (p->last_sent_us == 0) {
            due_us = now_us;
        } else {
            due_us = p->last_sent_us + DKS_CREDIT_INTERVAL_US;
        }
    }

    if (p->next_due_us == INT64_MAX || due_us < p->next_due_us) {
        p->next_due_us = due_us;
    }
}

int64_t dks_credit_pacer_next_due_us(const dks_credit_pacer_t *p, size_t remaining_bytes)
{
    if (!p || !p->active) {
        return INT64_MAX;
    }
    if (p->pending) {
        return p->next_due_us;
    }
    if (remaining_bytes > 0U) {
        return p->last_sent_us + DKS_CREDIT_INTERVAL_US;
    }
    return INT64_MAX;
}

bool dks_credit_pacer_poll(dks_credit_pacer_t *p,
                           size_t remaining_bytes,
                           int64_t now_us,
                           uint32_t *out_session_id,
                           uint32_t *out_written,
                           int64_t *out_next_due_us)
{
    if (!p || !p->active) {
        if (out_next_due_us) {
            *out_next_due_us = INT64_MAX;
        }
        return false;
    }

    int64_t due_us = dks_credit_pacer_next_due_us(p, remaining_bytes);
    if (due_us != INT64_MAX && now_us >= due_us) {
        if (out_session_id) {
            *out_session_id = p->session_id;
        }
        if (out_written) {
            *out_written = p->last_written;
        }
        p->pending = false;
        p->last_sent_us = now_us;
        p->next_due_us = INT64_MAX;
        if (out_next_due_us) {
            *out_next_due_us = (remaining_bytes > 0U) ? (now_us + DKS_CREDIT_INTERVAL_US) : INT64_MAX;
        }
        return true;
    }

    if (out_next_due_us) {
        *out_next_due_us = due_us;
    }
    return false;
}

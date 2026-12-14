#include "dks_text_pacer.h"

#include <string.h>

static void refill_tokens(dks_text_pacer_t *p, int64_t now_us)
{
    if (!p->initialized) {
        p->initialized = true;
        p->tokens = DKS_TEXT_PACER_BURST;
        p->last_refill_us = now_us;
        return;
    }
    if (now_us <= p->last_refill_us) {
        return;
    }
    int64_t elapsed = now_us - p->last_refill_us;
    int64_t add = elapsed / DKS_TEXT_PACER_REFILL_US;
    if (add > 0) {
        uint64_t total = (uint64_t)p->tokens + (uint64_t)add;
        if (total >= DKS_TEXT_PACER_BURST) {
            p->tokens = DKS_TEXT_PACER_BURST;
            p->last_refill_us = now_us;
        } else {
            p->tokens = (uint32_t)total;
            p->last_refill_us += add * DKS_TEXT_PACER_REFILL_US;
        }
    }
}

void dks_text_pacer_init(dks_text_pacer_t *p, int64_t now_us)
{
    if (!p) {
        return;
    }
    memset(p, 0, sizeof(*p));
    p->initialized = true;
    p->tokens = DKS_TEXT_PACER_BURST;
    p->last_refill_us = now_us;
}

void dks_text_pacer_reset(dks_text_pacer_t *p, int64_t now_us)
{
    dks_text_pacer_init(p, now_us);
}

static bool push_ring(dks_text_slot_t *q,
                      size_t cap,
                      size_t *head,
                      size_t *count,
                      const char *msg,
                      size_t len)
{
    if (*count >= cap) {
        return false;
    }
    size_t tail = (*head + *count) % cap;
    memcpy(q[tail].data, msg, len);
    q[tail].data[len] = '\0';
    q[tail].len = len;
    (*count)++;
    return true;
}

static void pop_ring(dks_text_slot_t *q,
                     size_t cap,
                     size_t *head,
                     size_t *count,
                     char *out_buf,
                     size_t out_cap,
                     size_t *out_len)
{
    const dks_text_slot_t *slot = &q[*head];
    size_t copy_len = slot->len;
    if (copy_len >= out_cap) {
        copy_len = out_cap - 1U;
    }
    memcpy(out_buf, slot->data, copy_len);
    out_buf[copy_len] = '\0';
    if (out_len) {
        *out_len = copy_len;
    }
    *head = (*head + 1U) % cap;
    (*count)--;
}

bool dks_text_pacer_enqueue(dks_text_pacer_t *p,
                            dks_text_prio_t prio,
                            const char *msg,
                            size_t len)
{
    if (!p || !msg || len == 0 || len > DKS_TEXT_PACER_MAX_MSG) {
        return false;
    }

    switch (prio) {
    case DKS_TEXT_PRIO_1_AUTH_HELLO_ACK:
        return push_ring(p->q1, DKS_TEXT_PACER_Q1_CAP, &p->q1_head, &p->q1_count, msg, len);
    case DKS_TEXT_PRIO_2_CREDIT:
        /* Coalesce to newest credit message */
        memcpy(p->q2[0].data, msg, len);
        p->q2[0].data[len] = '\0';
        p->q2[0].len = len;
        p->q2_count = 1U;
        return true;
    case DKS_TEXT_PRIO_3_ADMIN_RESULT:
        return push_ring(p->q3, DKS_TEXT_PACER_Q3_CAP, &p->q3_head, &p->q3_count, msg, len);
    case DKS_TEXT_PRIO_4_TELEMETRY:
        return push_ring(p->q4, DKS_TEXT_PACER_Q4_CAP, &p->q4_head, &p->q4_count, msg, len);
    default:
        return false;
    }
}

void dks_text_pacer_drop_credit(dks_text_pacer_t *p)
{
    if (!p) {
        return;
    }
    p->q2_count = 0U;
    memset(p->q2, 0, sizeof(p->q2));
}

size_t dks_text_pacer_pending_count(const dks_text_pacer_t *p)
{
    if (!p) {
        return 0;
    }
    return p->q1_count + p->q2_count + p->q3_count + p->q4_count;
}

bool dks_text_pacer_dequeue_gated(dks_text_pacer_t *p,
                                  int64_t now_us,
                                  bool allow_app_msgs,
                                  char *out_buf,
                                  size_t out_cap,
                                  size_t *out_len,
                                  int64_t *out_next_token_us)
{
    if (!p || !out_buf || out_cap < 2U) {
        if (out_next_token_us) {
            *out_next_token_us = INT64_MAX;
        }
        return false;
    }

    refill_tokens(p, now_us);

    size_t eligible_count = allow_app_msgs ? dks_text_pacer_pending_count(p) : p->q1_count;
    if (eligible_count == 0U) {
        if (out_next_token_us) {
            *out_next_token_us = INT64_MAX;
        }
        return false;
    }

    if (p->tokens == 0U) {
        if (out_next_token_us) {
            *out_next_token_us = p->last_refill_us + DKS_TEXT_PACER_REFILL_US;
        }
        return false;
    }

    if (p->q1_count > 0U) {
        pop_ring(p->q1, DKS_TEXT_PACER_Q1_CAP, &p->q1_head, &p->q1_count, out_buf, out_cap, out_len);
    } else if (p->q2_count > 0U) {
        size_t copy_len = p->q2[0].len;
        if (copy_len >= out_cap) {
            copy_len = out_cap - 1U;
        }
        memcpy(out_buf, p->q2[0].data, copy_len);
        out_buf[copy_len] = '\0';
        if (out_len) {
            *out_len = copy_len;
        }
        p->q2_count = 0U;
    } else if (p->q3_count > 0U) {
        pop_ring(p->q3, DKS_TEXT_PACER_Q3_CAP, &p->q3_head, &p->q3_count, out_buf, out_cap, out_len);
    } else {
        pop_ring(p->q4, DKS_TEXT_PACER_Q4_CAP, &p->q4_head, &p->q4_count, out_buf, out_cap, out_len);
    }

    if (p->tokens == DKS_TEXT_PACER_BURST) {
        p->last_refill_us = now_us;
    }
    p->tokens--;

    if (out_next_token_us) {
        size_t rem_eligible = allow_app_msgs ? dks_text_pacer_pending_count(p) : p->q1_count;
        if (rem_eligible == 0U) {
            *out_next_token_us = INT64_MAX;
        } else if (p->tokens > 0U) {
            *out_next_token_us = now_us;
        } else {
            *out_next_token_us = p->last_refill_us + DKS_TEXT_PACER_REFILL_US;
        }
    }
    return true;
}

bool dks_text_pacer_dequeue(dks_text_pacer_t *p,
                            int64_t now_us,
                            char *out_buf,
                            size_t out_cap,
                            size_t *out_len,
                            int64_t *out_next_token_us)
{
    return dks_text_pacer_dequeue_gated(
        p, now_us, true, out_buf, out_cap, out_len, out_next_token_us);
}

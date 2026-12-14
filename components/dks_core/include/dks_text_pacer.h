#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_TEXT_PACER_BURST       16U
#define DKS_TEXT_PACER_RATE_PER_S  8U
#define DKS_TEXT_PACER_REFILL_US   125000LL
#define DKS_TEXT_PACER_MAX_MSG     4096U

typedef enum {
    DKS_TEXT_PRIO_1_AUTH_HELLO_ACK = 0, /* auth, hello, session_ack */
    DKS_TEXT_PRIO_2_CREDIT = 1,         /* credit (coalesced to newest) */
    DKS_TEXT_PRIO_3_ADMIN_RESULT = 2,   /* admin_result */
    DKS_TEXT_PRIO_4_TELEMETRY = 3,      /* error, status, console_*, ota_*, button */
    DKS_TEXT_PRIO_COUNT = 4
} dks_text_prio_t;

#define DKS_TEXT_PACER_Q1_CAP 4U
#define DKS_TEXT_PACER_Q2_CAP 1U
#define DKS_TEXT_PACER_Q3_CAP 4U
#define DKS_TEXT_PACER_Q4_CAP 8U

typedef struct {
    size_t len;
    char data[DKS_TEXT_PACER_MAX_MSG + 1U];
} dks_text_slot_t;

typedef struct {
    uint32_t tokens;
    int64_t last_refill_us;
    bool initialized;

    dks_text_slot_t q1[DKS_TEXT_PACER_Q1_CAP];
    size_t q1_head;
    size_t q1_count;

    dks_text_slot_t q2[DKS_TEXT_PACER_Q2_CAP];
    size_t q2_count;

    dks_text_slot_t q3[DKS_TEXT_PACER_Q3_CAP];
    size_t q3_head;
    size_t q3_count;

    dks_text_slot_t q4[DKS_TEXT_PACER_Q4_CAP];
    size_t q4_head;
    size_t q4_count;
} dks_text_pacer_t;

void dks_text_pacer_init(dks_text_pacer_t *p, int64_t now_us);
void dks_text_pacer_reset(dks_text_pacer_t *p, int64_t now_us);

/* Enqueue a text message at the given priority. Tier 2 coalesces to newest. */
bool dks_text_pacer_enqueue(dks_text_pacer_t *p,
                            dks_text_prio_t prio,
                            const char *msg,
                            size_t len);

/* Drop any pending Tier 2 credit frame (e.g. on session open/close/abort). */
void dks_text_pacer_drop_credit(dks_text_pacer_t *p);

/*
 * Attempt to dequeue the highest-priority message if a token is available at now_us.
 * When allow_app_msgs is false, only Tier 1 (auth/hello/session_ack) is eligible.
 * Returns true if a message was copied into out_buf (NUL-terminated).
 * If eligible queued messages remain without tokens, *out_next_token_us is set to the
 * next token time; otherwise *out_next_token_us is INT64_MAX.
 */
bool dks_text_pacer_dequeue_gated(dks_text_pacer_t *p,
                                  int64_t now_us,
                                  bool allow_app_msgs,
                                  char *out_buf,
                                  size_t out_cap,
                                  size_t *out_len,
                                  int64_t *out_next_token_us);

bool dks_text_pacer_dequeue(dks_text_pacer_t *p,
                            int64_t now_us,
                            char *out_buf,
                            size_t out_cap,
                            size_t *out_len,
                            int64_t *out_next_token_us);

size_t dks_text_pacer_pending_count(const dks_text_pacer_t *p);

#ifdef __cplusplus
}
#endif

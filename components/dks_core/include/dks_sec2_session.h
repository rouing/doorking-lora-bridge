#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_SEC2_IDLE_TIMEOUT_S     300U
#define DKS_SEC2_SALT_LEN           16U
#define DKS_SEC2_VERIFIER_LEN       384U
#define DKS_SEC2_GRANT_ID_MAX       65U  /* 1..64 ASCII + NUL */
#define DKS_SEC2_USERNAME_MAX       33U  /* 1..32 printable ASCII + NUL */
#define DKS_SEC2_LOCKOUT_THRESHOLD  5U
#define DKS_SEC2_LOCKOUT_S          60U
#define DKS_SEC2_CMD_MIN_PAYLOAD    17U  /* > 16 bytes (security2.c:552 underflow guard) */

typedef enum {
    DKS_SEC2_TRANSPORT_LAN = 0,
    DKS_SEC2_TRANSPORT_BLE = 1,
    DKS_SEC2_TRANSPORT_COUNT = 2,
} dks_sec2_transport_t;

typedef enum {
    DKS_SEC2_STATE_NONE = 0,
    DKS_SEC2_STATE_HANDSHAKING,
    DKS_SEC2_STATE_AUTHENTICATED,
    DKS_SEC2_STATE_EXPIRED,
} dks_sec2_session_state_t;

typedef enum {
    DKS_SEC2_MSG_CMD0 = 0,
    DKS_SEC2_MSG_CMD1,
    DKS_SEC2_MSG_APP_CMD,
} dks_sec2_msg_type_t;

typedef enum {
    DKS_SEC2_CRED_NONE = 0,
    DKS_SEC2_CRED_GRANT,
    DKS_SEC2_CRED_BREAK_GLASS,
} dks_sec2_cred_source_t;

typedef enum {
    DKS_SEC2_ACTION_OPEN_SESSION = 0,
    DKS_SEC2_ACTION_REPLACE_SESSION,
    DKS_SEC2_ACTION_HANDLE,
    DKS_SEC2_ACTION_REJECT,
} dks_sec2_action_t;

typedef enum {
    DKS_SEC2_COOKIE_NONE = 0,
    DKS_SEC2_COOKIE_SET,
    DKS_SEC2_COOKIE_CLEAR,
} dks_sec2_cookie_op_t;

typedef struct {
    bool active;
    char grant_id[DKS_SEC2_GRANT_ID_MAX];
    uint8_t salt[DKS_SEC2_SALT_LEN];
    uint8_t verifier[DKS_SEC2_VERIFIER_LEN];
    uint64_t expires_uptime_s;
} dks_sec2_grant_t;

typedef struct {
    bool valid;
    char username[DKS_SEC2_USERNAME_MAX];
    uint8_t salt[DKS_SEC2_SALT_LEN];
    uint8_t verifier[DKS_SEC2_VERIFIER_LEN];
    uint32_t generation;
} dks_sec2_user_t;

typedef struct {
    dks_sec2_cred_source_t source;
    uint8_t salt[DKS_SEC2_SALT_LEN];
    uint8_t verifier[DKS_SEC2_VERIFIER_LEN];
    uint32_t generation;
    char grant_id[DKS_SEC2_GRANT_ID_MAX];
} dks_sec2_cred_slot_t;

typedef struct {
    dks_sec2_transport_t transport;
    dks_sec2_session_state_t state;
    uint32_t cookie;
    uint64_t last_activity_s;
    uint32_t fail_count;
    uint64_t blocked_until_s;

    dks_sec2_cred_slot_t active_cred;
    bool has_pending_cred;
    dks_sec2_cred_slot_t pending_cred;
} dks_sec2_instance_t;

typedef struct {
    dks_sec2_grant_t grant;
    dks_sec2_user_t user;
    dks_sec2_instance_t instances[DKS_SEC2_TRANSPORT_COUNT];
} dks_sec2_mgr_t;

typedef struct {
    dks_sec2_action_t action;
    dks_sec2_cookie_op_t cookie_op;
    uint32_t new_cookie;
    uint16_t http_status;
    const char *error_code;
    uint32_t retry_after_s;
    bool close_protocomm;
} dks_sec2_decision_t;

typedef struct {
    bool authenticated;
    bool consumed_grant;
    uint16_t http_status;
    const char *error_code;
    dks_sec2_cookie_op_t cookie_op;
    uint32_t fail_count;
    uint32_t backoff_s;
} dks_sec2_cmd1_result_t;

typedef struct {
    bool transitioned_to_linked;
    bool should_zeroize_claim_code;
} dks_sec2_link_transition_t;

/* Initialize manager state (both LAN and BLE transport instances). */
void dks_sec2_mgr_init(dks_sec2_mgr_t *mgr);

/* Base64 validation/decoding helpers for RC-22 & RC-23. */
bool dks_sec2_decode_salt_b64(const char *b64, uint8_t out_salt[DKS_SEC2_SALT_LEN]);
bool dks_sec2_decode_verifier_b64(const char *b64, uint8_t out_verifier[DKS_SEC2_VERIFIER_LEN]);

/* Install or replace the RAM-only single-use online grant (RC-22). */
bool dks_sec2_set_grant(
    dks_sec2_mgr_t *mgr,
    const char *grant_id,
    const uint8_t salt[DKS_SEC2_SALT_LEN],
    const uint8_t verifier[DKS_SEC2_VERIFIER_LEN],
    uint64_t expires_uptime_s);

/* Install or replace the persisted break-glass user (RC-23). */
bool dks_sec2_set_break_glass_user(
    dks_sec2_mgr_t *mgr,
    const char *username,
    const uint8_t salt[DKS_SEC2_SALT_LEN],
    const uint8_t verifier[DKS_SEC2_VERIFIER_LEN],
    uint32_t generation);

/* Clear the RAM-only online grant (e.g. on WS disconnect). */
void dks_sec2_on_ws_disconnect(dks_sec2_mgr_t *mgr);

/*
 * Advance time: expire grant if TTL elapsed and expire any idle sessions (>= 300 s).
 * Returns bitmask of transports whose session timed out (bit 0 = LAN, bit 1 = BLE)
 * so the caller can close the underlying protocomm session.
 */
uint32_t dks_sec2_tick(dks_sec2_mgr_t *mgr, uint64_t now_s);

/*
 * Evaluate an incoming Security 2 request against PC-17 state table, lockout/backoff,
 * idle timeout, and the >16-byte /sec2/cmd payload guard.
 */
dks_sec2_decision_t dks_sec2_eval_request(
    dks_sec2_mgr_t *mgr,
    dks_sec2_transport_t transport,
    bool cookie_present,
    uint32_t cookie_val,
    dks_sec2_msg_type_t msg_type,
    size_t payload_len,
    uint64_t now_s,
    uint32_t next_cookie);

/* Record Cmd1 verification result (updates auth state, consumes grant, or increments backoff). */
dks_sec2_cmd1_result_t dks_sec2_on_cmd1_result(
    dks_sec2_mgr_t *mgr,
    dks_sec2_transport_t transport,
    bool ok,
    uint64_t now_s);

/* Close session on /sec2/cmd decrypt/handler error or explicit close, applying deferred swap. */
void dks_sec2_close_session(dks_sec2_mgr_t *mgr, dks_sec2_transport_t transport);

/* Query the currently active credential for a transport instance. */
const dks_sec2_cred_slot_t *dks_sec2_get_active_cred(
    const dks_sec2_mgr_t *mgr,
    dks_sec2_transport_t transport);

/* PC-16: linked 0 -> 1 transition ONLY on persisted local_user_set. */
dks_sec2_link_transition_t dks_sec2_on_local_user_persisted(bool *linked_flag);

#ifdef __cplusplus
}
#endif

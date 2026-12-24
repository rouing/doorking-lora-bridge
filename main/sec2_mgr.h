#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dks_sec2_session.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t http_status;
    const char *error_code;
    uint32_t retry_after_s;
    dks_sec2_cookie_op_t cookie_op;
    uint32_t new_cookie;
    uint8_t *outbuf;
    size_t outlen;
} sec2_mgr_reply_t;

esp_err_t sec2_mgr_init(void);

bool sec2_mgr_set_grant(const char *grant_id, const uint8_t salt[DKS_SEC2_SALT_LEN],
                        const uint8_t verifier[DKS_SEC2_VERIFIER_LEN], uint64_t expires_uptime_s);

bool sec2_mgr_set_local_user(const char *username, const uint8_t salt[DKS_SEC2_SALT_LEN],
                             const uint8_t verifier[DKS_SEC2_VERIFIER_LEN], uint32_t generation);

void sec2_mgr_on_ws_disconnect(void);
void sec2_mgr_tick(uint64_t now_s);

bool sec2_mgr_is_session_active(dks_sec2_transport_t transport);
bool sec2_mgr_is_session_authenticated(dks_sec2_transport_t transport);
uint32_t sec2_mgr_get_session_cookie(dks_sec2_transport_t transport);
void sec2_mgr_close_transport_session(dks_sec2_transport_t transport);

/* Classify a Protocomm Security 2 SessionData protobuf payload (CMD0 vs CMD1). */
dks_sec2_msg_type_t sec2_mgr_classify_session_msg(const uint8_t *buf, size_t len);

/* Called from the Security 2 command endpoint: end the session after the current reply is sent. */
void sec2_mgr_request_logout(dks_sec2_transport_t transport);

void sec2_mgr_handle_request(dks_sec2_transport_t transport, bool cookie_present, uint32_t cookie_val,
                             dks_sec2_msg_type_t msg_type, const uint8_t *inbuf, size_t inlen,
                             sec2_mgr_reply_t *out_reply);

#ifdef __cplusplus
}
#endif

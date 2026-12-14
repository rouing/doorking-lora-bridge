#include "dks_sec2_session.h"
#include "unity.h"

#include <string.h>

/* 16 bytes 0x00..0x0F -> base64 "AAECAwQFBgcICQoLDA0ODw==" */
static const char *VALID_SALT_B64 = "AAECAwQFBgcICQoLDA0ODw==";

/* 384 bytes of 0x41 ('A') -> 128 * "QUFB" (512 chars) */
static void make_valid_verifier_b64(char out[513])
{
    for (size_t i = 0U; i < 128U; i++) {
        memcpy(out + i * 4U, "QUFB", 4U);
    }
    out[512] = '\0';
}

static void fill_bytes(uint8_t *dst, size_t len, uint8_t val)
{
    memset(dst, val, len);
}

static void test_sec2_base64_validation(void)
{
    uint8_t salt[DKS_SEC2_SALT_LEN];
    uint8_t ver[DKS_SEC2_VERIFIER_LEN];
    char ver_b64[513];
    make_valid_verifier_b64(ver_b64);

    TEST_ASSERT_TRUE(dks_sec2_decode_salt_b64(VALID_SALT_B64, salt));
    for (uint8_t i = 0U; i < DKS_SEC2_SALT_LEN; i++) {
        TEST_ASSERT_EQUAL_UINT8(i, salt[i]);
    }

    TEST_ASSERT_TRUE(dks_sec2_decode_verifier_b64(ver_b64, ver));
    for (size_t i = 0U; i < DKS_SEC2_VERIFIER_LEN; i++) {
        TEST_ASSERT_EQUAL_UINT8(0x41U, ver[i]);
    }

    /* Wrong lengths: 15 bytes ("AAECAwQFBgcICQoLDA0O"), 17 bytes ("AAECAwQFBgcICQoLDA0ODxA=") */
    TEST_ASSERT_FALSE(dks_sec2_decode_salt_b64("AAECAwQFBgcICQoLDA0O", salt));
    TEST_ASSERT_FALSE(dks_sec2_decode_salt_b64("AAECAwQFBgcICQoLDA0ODxA=", salt));
    /* Non-zero trailing bits in padded quantum */
    TEST_ASSERT_FALSE(dks_sec2_decode_salt_b64("AAECAwQFBgcICQoLDA0ODx==", salt));
    /* Invalid characters / empty / NULL */
    TEST_ASSERT_FALSE(dks_sec2_decode_salt_b64("AAECAwQFBgcICQoLDA0ODw!=", salt));
    TEST_ASSERT_FALSE(dks_sec2_decode_salt_b64("", salt));
    TEST_ASSERT_FALSE(dks_sec2_decode_salt_b64(NULL, salt));

    /* Verifier wrong lengths (383 bytes, 385 bytes) */
    char short_ver[513];
    memcpy(short_ver, ver_b64, 513);
    short_ver[510] = 'Q';
    short_ver[511] = '='; /* 383 bytes */
    TEST_ASSERT_FALSE(dks_sec2_decode_verifier_b64(short_ver, ver));
    TEST_ASSERT_FALSE(dks_sec2_decode_verifier_b64(NULL, ver));

    /* Trivial verifiers v == 0 and v == 1 must be rejected */
    char zero_ver[513];
    memset(zero_ver, 'A', 512);
    zero_ver[512] = '\0';
    TEST_ASSERT_FALSE(dks_sec2_decode_verifier_b64(zero_ver, ver));

    char one_ver[513];
    memset(one_ver, 'A', 512);
    one_ver[511] = 'B'; /* last 3 bytes [0, 0, 1] -> "AAAB" */
    one_ver[512] = '\0';
    TEST_ASSERT_FALSE(dks_sec2_decode_verifier_b64(one_ver, ver));
}

static void test_sec2_credential_precedence_single_use_ttl_disconnect(void)
{
    dks_sec2_mgr_t mgr;
    dks_sec2_mgr_init(&mgr);

    uint8_t bg_salt[DKS_SEC2_SALT_LEN];
    uint8_t bg_ver[DKS_SEC2_VERIFIER_LEN];
    uint8_t gr_salt[DKS_SEC2_SALT_LEN];
    uint8_t gr_ver[DKS_SEC2_VERIFIER_LEN];
    fill_bytes(bg_salt, sizeof(bg_salt), 0x11U);
    fill_bytes(bg_ver, sizeof(bg_ver), 0x22U);
    fill_bytes(gr_salt, sizeof(gr_salt), 0x33U);
    fill_bytes(gr_ver, sizeof(gr_ver), 0x44U);

    TEST_ASSERT_EQUAL_INT(DKS_SEC2_CRED_NONE,
                          dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->source);

    TEST_ASSERT_TRUE(dks_sec2_set_break_glass_user(&mgr, "admin", bg_salt, bg_ver, 1U));
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_CRED_BREAK_GLASS,
                          dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->source);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_CRED_BREAK_GLASS,
                          dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_BLE)->source);

    /* Online grant takes precedence over break-glass */
    TEST_ASSERT_TRUE(dks_sec2_set_grant(&mgr, "grant-1", gr_salt, gr_ver, 100U));
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_CRED_GRANT,
                          dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->source);
    TEST_ASSERT_EQUAL_STRING("grant-1",
                             dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->grant_id);

    /* Single-use: Cmd0 -> Cmd1(ok) consumes grant */
    dks_sec2_decision_t d0 = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_CMD0, 400U, 10U, 0x1234U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_OPEN_SESSION, d0.action);

    dks_sec2_decision_t d1 = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, d0.new_cookie, DKS_SEC2_MSG_CMD1, 100U, 11U, 0U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_HANDLE, d1.action);

    dks_sec2_cmd1_result_t r1 = dks_sec2_on_cmd1_result(&mgr, DKS_SEC2_TRANSPORT_LAN, true, 11U);
    TEST_ASSERT_TRUE(r1.authenticated);
    TEST_ASSERT_TRUE(r1.consumed_grant);

    /* BLE (idle) immediately falls back to break-glass; LAN defers until session closes */
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_CRED_BREAK_GLASS,
                          dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_BLE)->source);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_CRED_GRANT,
                          dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->source);
    dks_sec2_close_session(&mgr, DKS_SEC2_TRANSPORT_LAN);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_CRED_BREAK_GLASS,
                          dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->source);

    /* TTL expiry clears unused grant */
    TEST_ASSERT_TRUE(dks_sec2_set_grant(&mgr, "grant-2", gr_salt, gr_ver, 200U));
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_CRED_GRANT,
                          dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->source);
    (void)dks_sec2_tick(&mgr, 199U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_CRED_GRANT,
                          dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->source);
    (void)dks_sec2_tick(&mgr, 200U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_CRED_BREAK_GLASS,
                          dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->source);

    /* WS disconnect clears unused grant */
    TEST_ASSERT_TRUE(dks_sec2_set_grant(&mgr, "grant-3", gr_salt, gr_ver, 500U));
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_CRED_GRANT,
                          dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->source);
    dks_sec2_on_ws_disconnect(&mgr);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_CRED_BREAK_GLASS,
                          dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->source);
}

static void test_sec2_pc17_state_table_all_cells(void)
{
    dks_sec2_mgr_t mgr;
    dks_sec2_mgr_init(&mgr);

    /* 1. State NONE: CMD1 & APP_CMD (absent or present cookie) -> 401 sec2_session_expired + CLEAR */
    dks_sec2_decision_t d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_CMD1, 64U, 1U, 0U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_REJECT, d.action);
    TEST_ASSERT_EQUAL_UINT16(401U, d.http_status);
    TEST_ASSERT_EQUAL_STRING("sec2_session_expired", d.error_code);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_COOKIE_CLEAR, d.cookie_op);

    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, 0x999U, DKS_SEC2_MSG_APP_CMD, 32U, 1U, 0U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_REJECT, d.action);
    TEST_ASSERT_EQUAL_UINT16(401U, d.http_status);
    TEST_ASSERT_EQUAL_STRING("sec2_session_expired", d.error_code);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_COOKIE_CLEAR, d.cookie_op);

    /* 2. State NONE: CMD0 (with stale cookie) -> OPEN_SESSION + rotated SET_COOKIE */
    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, 0x999U, DKS_SEC2_MSG_CMD0, 400U, 2U, 0x100U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_OPEN_SESSION, d.action);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_COOKIE_SET, d.cookie_op);
    TEST_ASSERT_EQUAL_UINT32(0x100U, d.new_cookie);

    /* 3. State HANDSHAKING: APP_CMD -> 401 sec2_session_expired + CLEAR */
    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, 0x100U, DKS_SEC2_MSG_APP_CMD, 32U, 3U, 0U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_REJECT, d.action);
    TEST_ASSERT_EQUAL_UINT16(401U, d.http_status);
    TEST_ASSERT_EQUAL_STRING("sec2_session_expired", d.error_code);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_COOKIE_CLEAR, d.cookie_op);

    /* 4. State HANDSHAKING: CMD1 with absent or wrong cookie -> 401 sec2_session_expired */
    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_CMD1, 64U, 4U, 0U);
    TEST_ASSERT_EQUAL_UINT16(401U, d.http_status);
    TEST_ASSERT_EQUAL_STRING("sec2_session_expired", d.error_code);

    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, 0x101U, DKS_SEC2_MSG_CMD1, 64U, 4U, 0U);
    TEST_ASSERT_EQUAL_UINT16(401U, d.http_status);
    TEST_ASSERT_EQUAL_STRING("sec2_session_expired", d.error_code);

    /* 5. State HANDSHAKING: fresh CMD0 (no cookie) replaces unauthenticated session & rotates cookie */
    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_CMD0, 400U, 5U, 0x100U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_REPLACE_SESSION, d.action);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_COOKIE_SET, d.cookie_op);
    TEST_ASSERT_NOT_EQUAL_UINT32(0x100U, d.new_cookie); /* rotated away from 0x100 */
    uint32_t c1 = d.new_cookie;

    /* 6. Complete handshake -> AUTHENTICATED */
    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, c1, DKS_SEC2_MSG_CMD1, 64U, 6U, 0U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_HANDLE, d.action);
    dks_sec2_cmd1_result_t r = dks_sec2_on_cmd1_result(&mgr, DKS_SEC2_TRANSPORT_LAN, true, 6U);
    TEST_ASSERT_TRUE(r.authenticated);

    /* 7. State AUTHENTICATED: CMD0 without cookie or wrong cookie -> 409 busy (session untouched) */
    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_CMD0, 400U, 7U, 0x300U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_REJECT, d.action);
    TEST_ASSERT_EQUAL_UINT16(409U, d.http_status);
    TEST_ASSERT_EQUAL_STRING("busy", d.error_code);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_COOKIE_NONE, d.cookie_op);

    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, c1 + 1U, DKS_SEC2_MSG_CMD0, 400U, 7U, 0x300U);
    TEST_ASSERT_EQUAL_UINT16(409U, d.http_status);
    TEST_ASSERT_EQUAL_STRING("busy", d.error_code);

    /* 8. State AUTHENTICATED: APP_CMD with wrong/absent cookie -> 401 sec2_session_expired */
    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_APP_CMD, 32U, 8U, 0U);
    TEST_ASSERT_EQUAL_UINT16(401U, d.http_status);
    TEST_ASSERT_EQUAL_STRING("sec2_session_expired", d.error_code);

    /* 9. State AUTHENTICATED: APP_CMD <= 16 bytes -> 400 sec2_invalid_payload BEFORE protocomm */
    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, c1, DKS_SEC2_MSG_APP_CMD, 16U, 9U, 0U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_REJECT, d.action);
    TEST_ASSERT_EQUAL_UINT16(400U, d.http_status);
    TEST_ASSERT_EQUAL_STRING("sec2_invalid_payload", d.error_code);
    TEST_ASSERT_TRUE(d.close_protocomm);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_COOKIE_CLEAR, d.cookie_op);

    /* Re-authenticate to test APP_CMD >= 17 bytes and owner CMD0 restart */
    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_CMD0, 400U, 10U, 0x400U);
    c1 = d.new_cookie;
    (void)dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, c1, DKS_SEC2_MSG_CMD1, 64U, 10U, 0U);
    (void)dks_sec2_on_cmd1_result(&mgr, DKS_SEC2_TRANSPORT_LAN, true, 10U);

    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, c1, DKS_SEC2_MSG_APP_CMD, 17U, 11U, 0U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_HANDLE, d.action);

    /* Owner CMD0 with matching cookie replaces session & rotates cookie */
    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, c1, DKS_SEC2_MSG_CMD0, 400U, 12U, 0x500U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_REPLACE_SESSION, d.action);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_COOKIE_SET, d.cookie_op);
    TEST_ASSERT_EQUAL_UINT32(0x500U, d.new_cookie);
}

static void test_sec2_idle_timeout_300s_and_pending_cred(void)
{
    dks_sec2_mgr_t mgr;
    dks_sec2_mgr_init(&mgr);

    uint8_t s1[DKS_SEC2_SALT_LEN], v1[DKS_SEC2_VERIFIER_LEN];
    uint8_t s2[DKS_SEC2_SALT_LEN], v2[DKS_SEC2_VERIFIER_LEN];
    fill_bytes(s1, sizeof(s1), 0x01U);
    fill_bytes(v1, sizeof(v1), 0x02U);
    fill_bytes(s2, sizeof(s2), 0x03U);
    fill_bytes(v2, sizeof(v2), 0x04U);

    TEST_ASSERT_TRUE(dks_sec2_set_break_glass_user(&mgr, "u1", s1, v1, 1U));

    dks_sec2_decision_t d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_CMD0, 400U, 1000U, 0x111U);
    uint32_t cookie = d.new_cookie;
    (void)dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, cookie, DKS_SEC2_MSG_CMD1, 64U, 1000U, 0U);
    (void)dks_sec2_on_cmd1_result(&mgr, DKS_SEC2_TRANSPORT_LAN, true, 1000U);

    /* Update break-glass user while LAN session is active: deferred on LAN, immediate on BLE */
    TEST_ASSERT_TRUE(dks_sec2_set_break_glass_user(&mgr, "u2", s2, v2, 2U));
    TEST_ASSERT_EQUAL_UINT32(1U, dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->generation);
    TEST_ASSERT_EQUAL_UINT32(2U, dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_BLE)->generation);

    /* 299 s idle: still alive */
    TEST_ASSERT_EQUAL_UINT32(0U, dks_sec2_tick(&mgr, 1299U));
    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, cookie, DKS_SEC2_MSG_APP_CMD, 32U, 1299U, 0U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_HANDLE, d.action);

    /* Activity reset timer to 1299; at 1598 (299 s later) still alive, at 1599 (300 s) expires */
    TEST_ASSERT_EQUAL_UINT32(0U, dks_sec2_tick(&mgr, 1598U));
    uint32_t mask = dks_sec2_tick(&mgr, 1599U);
    TEST_ASSERT_EQUAL_UINT32((1U << DKS_SEC2_TRANSPORT_LAN), mask);

    /* Pending credential was applied on timeout */
    TEST_ASSERT_EQUAL_UINT32(2U, dks_sec2_get_active_cred(&mgr, DKS_SEC2_TRANSPORT_LAN)->generation);

    /* Stale client receives sec2_session_expired + CLEAR */
    d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, cookie, DKS_SEC2_MSG_APP_CMD, 32U, 1600U, 0U);
    TEST_ASSERT_EQUAL_UINT16(401U, d.http_status);
    TEST_ASSERT_EQUAL_STRING("sec2_session_expired", d.error_code);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_COOKIE_CLEAR, d.cookie_op);
}

static void test_sec2_backoff_and_lockout_per_transport(void)
{
    dks_sec2_mgr_t mgr;
    dks_sec2_mgr_init(&mgr);

    uint64_t t = 100U;
    const uint32_t expected_backoff[] = { 1U, 2U, 4U, 8U, 60U };

    for (size_t i = 0U; i < 5U; i++) {
        dks_sec2_decision_t d = dks_sec2_eval_request(
            &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_CMD0, 400U, t, (uint32_t)(i + 1U));
        TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_OPEN_SESSION, d.action);

        (void)dks_sec2_eval_request(
            &mgr, DKS_SEC2_TRANSPORT_LAN, true, d.new_cookie, DKS_SEC2_MSG_CMD1, 64U, t, 0U);
        dks_sec2_cmd1_result_t r = dks_sec2_on_cmd1_result(&mgr, DKS_SEC2_TRANSPORT_LAN, false, t);
        TEST_ASSERT_FALSE(r.authenticated);
        TEST_ASSERT_EQUAL_UINT16(401U, r.http_status);
        TEST_ASSERT_EQUAL_STRING("sec2_auth_failed", r.error_code);
        TEST_ASSERT_EQUAL_INT(DKS_SEC2_COOKIE_CLEAR, r.cookie_op);
        TEST_ASSERT_EQUAL_UINT32((uint32_t)(i + 1U), r.fail_count);
        TEST_ASSERT_EQUAL_UINT32(expected_backoff[i], r.backoff_s);

        /* Immediately blocked before backoff expires */
        dks_sec2_decision_t blk = dks_sec2_eval_request(
            &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_CMD0, 400U, t + expected_backoff[i] - 1U, 99U);
        TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_REJECT, blk.action);
        TEST_ASSERT_EQUAL_UINT16(429U, blk.http_status);
        TEST_ASSERT_EQUAL_STRING("auth_locked_out", blk.error_code);
        TEST_ASSERT_EQUAL_UINT32(1U, blk.retry_after_s);

        /* BLE transport is completely independent and NOT locked out */
        dks_sec2_decision_t ble = dks_sec2_eval_request(
            &mgr, DKS_SEC2_TRANSPORT_BLE, false, 0U, DKS_SEC2_MSG_CMD0, 400U, t, 0xB00U + (uint32_t)i);
        TEST_ASSERT_NOT_EQUAL_INT(DKS_SEC2_ACTION_REJECT, ble.action);

        t += expected_backoff[i];
    }

    /* After 60 s lockout expires, a successful handshake resets fail_count to 0 */
    dks_sec2_decision_t ok_d = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_CMD0, 400U, t, 0x777U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_OPEN_SESSION, ok_d.action);
    (void)dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, ok_d.new_cookie, DKS_SEC2_MSG_CMD1, 64U, t, 0U);
    dks_sec2_cmd1_result_t ok_r = dks_sec2_on_cmd1_result(&mgr, DKS_SEC2_TRANSPORT_LAN, true, t);
    TEST_ASSERT_TRUE(ok_r.authenticated);
    TEST_ASSERT_EQUAL_UINT32(0U, mgr.instances[DKS_SEC2_TRANSPORT_LAN].fail_count);
}

static void test_sec2_grant_revocation_and_cross_transport_single_use(void)
{
    dks_sec2_mgr_t mgr;
    dks_sec2_mgr_init(&mgr);

    uint8_t gr_salt[DKS_SEC2_SALT_LEN], gr_ver[DKS_SEC2_VERIFIER_LEN];
    fill_bytes(gr_salt, sizeof(gr_salt), 0x55U);
    fill_bytes(gr_ver, sizeof(gr_ver), 0x66U);

    /* 1. Grant revocation during HANDSHAKING */
    TEST_ASSERT_TRUE(dks_sec2_set_grant(&mgr, "grant-rev", gr_salt, gr_ver, 500U));
    dks_sec2_decision_t d0 = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_CMD0, 400U, 10U, 0x111U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_OPEN_SESSION, d0.action);

    dks_sec2_on_ws_disconnect(&mgr);
    dks_sec2_decision_t d1 = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, d0.new_cookie, DKS_SEC2_MSG_CMD1, 64U, 11U, 0U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_HANDLE, d1.action);
    dks_sec2_cmd1_result_t r1 = dks_sec2_on_cmd1_result(&mgr, DKS_SEC2_TRANSPORT_LAN, true, 11U);
    TEST_ASSERT_FALSE(r1.authenticated);
    TEST_ASSERT_EQUAL_UINT16(401U, r1.http_status);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_COOKIE_CLEAR, r1.cookie_op);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_STATE_NONE, mgr.instances[DKS_SEC2_TRANSPORT_LAN].state);

    /* 2. Two-transport single-use: both LAN and BLE enter HANDSHAKING on one grant */
    TEST_ASSERT_TRUE(dks_sec2_set_grant(&mgr, "grant-race", gr_salt, gr_ver, 600U));
    dks_sec2_decision_t lan0 = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, false, 0U, DKS_SEC2_MSG_CMD0, 400U, 20U, 0x222U);
    dks_sec2_decision_t ble0 = dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_BLE, false, 0U, DKS_SEC2_MSG_CMD0, 400U, 20U, 0x333U);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_OPEN_SESSION, lan0.action);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_ACTION_OPEN_SESSION, ble0.action);

    /* LAN completes Cmd1 first -> succeeds and consumes grant */
    (void)dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_LAN, true, lan0.new_cookie, DKS_SEC2_MSG_CMD1, 64U, 21U, 0U);
    dks_sec2_cmd1_result_t lan_r = dks_sec2_on_cmd1_result(&mgr, DKS_SEC2_TRANSPORT_LAN, true, 21U);
    TEST_ASSERT_TRUE(lan_r.authenticated);
    TEST_ASSERT_TRUE(lan_r.consumed_grant);

    /* BLE completes Cmd1 second -> MUST fail */
    (void)dks_sec2_eval_request(
        &mgr, DKS_SEC2_TRANSPORT_BLE, true, ble0.new_cookie, DKS_SEC2_MSG_CMD1, 64U, 22U, 0U);
    dks_sec2_cmd1_result_t ble_r = dks_sec2_on_cmd1_result(&mgr, DKS_SEC2_TRANSPORT_BLE, true, 22U);
    TEST_ASSERT_FALSE(ble_r.authenticated);
    TEST_ASSERT_EQUAL_UINT16(401U, ble_r.http_status);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_COOKIE_CLEAR, ble_r.cookie_op);
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_STATE_NONE, mgr.instances[DKS_SEC2_TRANSPORT_BLE].state);
}

static void test_sec2_verifier_rejects_ge_n(void)
{
    uint8_t ver[DKS_SEC2_VERIFIER_LEN];
    /* RFC 5054 3072-bit N itself, N+1.. (all 0xFF) rejected; N-1 accepted. */
    TEST_ASSERT_FALSE(dks_sec2_decode_verifier_b64(
        "///////////JD9qiIWjCNMTGYouA3BzRKQJOCIpnzHQCC76mOxObIlFKCHmONATd75UZs806QxswKwpt8l8UN0/hNW1tUcJF5IW1dmJefsb0TELppjftawv/XLb0Brft7jhr+1qJn6WunyQRfEsf5kkoZlHs5Fs9wgB8uKFjvwWY2kg2HFXTmmkWP6j9JM9fg2VdI9yjrZYcYvNWIIVSu57VKQdwlpZtZww1Tkq8mATxdGwIyhghfDKQXkYuNs474553LBgOhgObJ4Oi7Aeij7XFXfBvTFLJ3ivL9pVYFxg5lUl86pVq5RXSJhiY+gUQFXKOWoqqxC2tMxcNBFB6M6hVIavfHLpk7PuFBFjb7wqK6nFXXQYMfbOXD4Wm4eTHq/WujNsJM9cejJTgSiVhnc7j0iYa0u5r8S/6BtmKCGTYdgJzPshqZFIfKxgXeyAMu+EXV3phXWx3CYjAutlG4gjiT6B05asxQ9tb/OD9EI5LgtEgqTrSyv//////////", ver));
    TEST_ASSERT_FALSE(dks_sec2_decode_verifier_b64(
        "////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////", ver));
    TEST_ASSERT_TRUE(dks_sec2_decode_verifier_b64(
        "///////////JD9qiIWjCNMTGYouA3BzRKQJOCIpnzHQCC76mOxObIlFKCHmONATd75UZs806QxswKwpt8l8UN0/hNW1tUcJF5IW1dmJefsb0TELppjftawv/XLb0Brft7jhr+1qJn6WunyQRfEsf5kkoZlHs5Fs9wgB8uKFjvwWY2kg2HFXTmmkWP6j9JM9fg2VdI9yjrZYcYvNWIIVSu57VKQdwlpZtZww1Tkq8mATxdGwIyhghfDKQXkYuNs474553LBgOhgObJ4Oi7Aeij7XFXfBvTFLJ3ivL9pVYFxg5lUl86pVq5RXSJhiY+gUQFXKOWoqqxC2tMxcNBFB6M6hVIavfHLpk7PuFBFjb7wqK6nFXXQYMfbOXD4Wm4eTHq/WujNsJM9cejJTgSiVhnc7j0iYa0u5r8S/6BtmKCGTYdgJzPshqZFIfKxgXeyAMu+EXV3phXWx3CYjAutlG4gjiT6B05asxQ9tb/OD9EI5LgtEgqTrSyv/////////+", ver));
}

static void test_sec2_classify_session_msg(void)
{
    dks_sec2_msg_type_t t = DKS_SEC2_MSG_APP_CMD;

    /* SessionData{ sec_ver(2)=2 varint; sec2(12)= Sec2Payload{ msg(1)=0, sc0(20)={} } } */
    const uint8_t cmd0[] = {0x10, 0x02, 0x62, 0x05, 0x08, 0x00, 0xA2, 0x01, 0x00};
    /* msg(1)=2, sc1(22)={} */
    const uint8_t cmd1[] = {0x62, 0x05, 0x08, 0x02, 0xB2, 0x01, 0x00};
    TEST_ASSERT_TRUE(dks_sec2_classify_session_msg(cmd0, sizeof(cmd0), &t));
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_MSG_CMD0, t);
    TEST_ASSERT_TRUE(dks_sec2_classify_session_msg(cmd1, sizeof(cmd1), &t));
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_MSG_CMD1, t);

    /* Unknown fields of wire types 1 (fixed64) and 5 (fixed32) are skipped, before and inside sec2. */
    const uint8_t skip[] = {
        0x09, 1, 2, 3, 4, 5, 6, 7, 8,       /* field 1, wt 1 */
        0x15, 1, 2, 3, 4,                   /* field 2, wt 5 */
        0x62, 0x0E,                         /* sec2, 14 bytes */
        0x11, 1, 2, 3, 4, 5, 6, 7, 8,       /* field 2, wt 1 */
        0x08, 0x00,                         /* msg = 0 */
        0xA2, 0x01, 0x00                    /* sc0 */
    };
    t = DKS_SEC2_MSG_APP_CMD;
    TEST_ASSERT_TRUE(dks_sec2_classify_session_msg(skip, sizeof(skip), &t));
    TEST_ASSERT_EQUAL_INT(DKS_SEC2_MSG_CMD0, t);

    /* Mismatched msg/payload, missing sec2, groups (wt 3), truncated fixed fields, truncated length. */
    const uint8_t mismatch[] = {0x62, 0x05, 0x08, 0x02, 0xA2, 0x01, 0x00};
    const uint8_t no_sec2[] = {0x10, 0x02};
    const uint8_t group[] = {0x0B};
    const uint8_t trunc64[] = {0x09, 1, 2, 3};
    const uint8_t trunc32[] = {0x15, 1, 2};
    const uint8_t trunc_len[] = {0x62, 0x05, 0x08, 0x00};
    TEST_ASSERT_FALSE(dks_sec2_classify_session_msg(mismatch, sizeof(mismatch), &t));
    TEST_ASSERT_FALSE(dks_sec2_classify_session_msg(no_sec2, sizeof(no_sec2), &t));
    TEST_ASSERT_FALSE(dks_sec2_classify_session_msg(group, sizeof(group), &t));
    TEST_ASSERT_FALSE(dks_sec2_classify_session_msg(trunc64, sizeof(trunc64), &t));
    TEST_ASSERT_FALSE(dks_sec2_classify_session_msg(trunc32, sizeof(trunc32), &t));
    TEST_ASSERT_FALSE(dks_sec2_classify_session_msg(trunc_len, sizeof(trunc_len), &t));
    TEST_ASSERT_FALSE(dks_sec2_classify_session_msg(NULL, 0U, &t));
    TEST_ASSERT_FALSE(dks_sec2_classify_session_msg(cmd0, 0U, &t));
}

void register_sec2_session_tests(void)
{
    RUN_TEST(test_sec2_base64_validation);
    RUN_TEST(test_sec2_credential_precedence_single_use_ttl_disconnect);
    RUN_TEST(test_sec2_pc17_state_table_all_cells);
    RUN_TEST(test_sec2_idle_timeout_300s_and_pending_cred);
    RUN_TEST(test_sec2_backoff_and_lockout_per_transport);
    RUN_TEST(test_sec2_verifier_rejects_ge_n);
    RUN_TEST(test_sec2_classify_session_msg);
    RUN_TEST(test_sec2_grant_revocation_and_cross_transport_single_use);
}

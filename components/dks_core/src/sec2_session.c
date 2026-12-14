#include "dks_sec2_session.h"

#include <stdio.h>
#include <string.h>

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (int)(c - 'A');
    }
    if (c >= 'a' && c <= 'z') {
        return (int)(c - 'a') + 26;
    }
    if (c >= '0' && c <= '9') {
        return (int)(c - '0') + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

static bool decode_b64_exact(const char *b64, uint8_t *out, size_t expected_len)
{
    if (!b64 || !out || expected_len == 0U) {
        return false;
    }

    size_t len = strlen(b64);
    if (len == 0U || (len % 4U) != 0U) {
        return false;
    }

    size_t max_decoded = (len / 4U) * 3U;
    if (max_decoded < expected_len || max_decoded > expected_len + 2U) {
        return false;
    }

    size_t out_idx = 0U;
    for (size_t i = 0U; i < len; i += 4U) {
        unsigned char c0 = (unsigned char)b64[i];
        unsigned char c1 = (unsigned char)b64[i + 1U];
        unsigned char c2 = (unsigned char)b64[i + 2U];
        unsigned char c3 = (unsigned char)b64[i + 3U];

        int v0 = b64_val(c0);
        int v1 = b64_val(c1);
        if (v0 < 0 || v1 < 0) {
            return false;
        }

        bool pad2 = (c2 == '=');
        bool pad3 = (c3 == '=');
        bool is_last = (i + 4U == len);

        if ((pad2 || pad3) && !is_last) {
            return false;
        }
        if (pad2 && !pad3) {
            return false;
        }

        int v2 = 0;
        int v3 = 0;
        if (!pad2) {
            v2 = b64_val(c2);
            if (v2 < 0) {
                return false;
            }
        }
        if (!pad3) {
            v3 = b64_val(c3);
            if (v3 < 0) {
                return false;
            }
        }

        /* Enforce zeroed unused trailing bits in padded quanta */
        if (pad2 && (v1 & 0x0F) != 0) {
            return false;
        }
        if (!pad2 && pad3 && (v2 & 0x03) != 0) {
            return false;
        }

        uint32_t triple = ((uint32_t)v0 << 18) |
                          ((uint32_t)v1 << 12) |
                          ((uint32_t)v2 << 6) |
                          (uint32_t)v3;

        if (out_idx >= expected_len) {
            return false;
        }
        out[out_idx++] = (uint8_t)((triple >> 16) & 0xFFU);

        if (!pad2) {
            if (out_idx >= expected_len) {
                return false;
            }
            out[out_idx++] = (uint8_t)((triple >> 8) & 0xFFU);
        }
        if (!pad3) {
            if (out_idx >= expected_len) {
                return false;
            }
            out[out_idx++] = (uint8_t)(triple & 0xFFU);
        }
    }

    return out_idx == expected_len;
}

bool dks_sec2_decode_salt_b64(const char *b64, uint8_t out_salt[DKS_SEC2_SALT_LEN])
{
    return decode_b64_exact(b64, out_salt, DKS_SEC2_SALT_LEN);
}

/* RFC 5054 Appendix A 3072-bit safe prime N (big-endian). Verifiers must be < N. */
static const uint8_t k_srp_n3072[DKS_SEC2_VERIFIER_LEN] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC9, 0x0F, 0xDA, 0xA2,
    0x21, 0x68, 0xC2, 0x34, 0xC4, 0xC6, 0x62, 0x8B, 0x80, 0xDC, 0x1C, 0xD1,
    0x29, 0x02, 0x4E, 0x08, 0x8A, 0x67, 0xCC, 0x74, 0x02, 0x0B, 0xBE, 0xA6,
    0x3B, 0x13, 0x9B, 0x22, 0x51, 0x4A, 0x08, 0x79, 0x8E, 0x34, 0x04, 0xDD,
    0xEF, 0x95, 0x19, 0xB3, 0xCD, 0x3A, 0x43, 0x1B, 0x30, 0x2B, 0x0A, 0x6D,
    0xF2, 0x5F, 0x14, 0x37, 0x4F, 0xE1, 0x35, 0x6D, 0x6D, 0x51, 0xC2, 0x45,
    0xE4, 0x85, 0xB5, 0x76, 0x62, 0x5E, 0x7E, 0xC6, 0xF4, 0x4C, 0x42, 0xE9,
    0xA6, 0x37, 0xED, 0x6B, 0x0B, 0xFF, 0x5C, 0xB6, 0xF4, 0x06, 0xB7, 0xED,
    0xEE, 0x38, 0x6B, 0xFB, 0x5A, 0x89, 0x9F, 0xA5, 0xAE, 0x9F, 0x24, 0x11,
    0x7C, 0x4B, 0x1F, 0xE6, 0x49, 0x28, 0x66, 0x51, 0xEC, 0xE4, 0x5B, 0x3D,
    0xC2, 0x00, 0x7C, 0xB8, 0xA1, 0x63, 0xBF, 0x05, 0x98, 0xDA, 0x48, 0x36,
    0x1C, 0x55, 0xD3, 0x9A, 0x69, 0x16, 0x3F, 0xA8, 0xFD, 0x24, 0xCF, 0x5F,
    0x83, 0x65, 0x5D, 0x23, 0xDC, 0xA3, 0xAD, 0x96, 0x1C, 0x62, 0xF3, 0x56,
    0x20, 0x85, 0x52, 0xBB, 0x9E, 0xD5, 0x29, 0x07, 0x70, 0x96, 0x96, 0x6D,
    0x67, 0x0C, 0x35, 0x4E, 0x4A, 0xBC, 0x98, 0x04, 0xF1, 0x74, 0x6C, 0x08,
    0xCA, 0x18, 0x21, 0x7C, 0x32, 0x90, 0x5E, 0x46, 0x2E, 0x36, 0xCE, 0x3B,
    0xE3, 0x9E, 0x77, 0x2C, 0x18, 0x0E, 0x86, 0x03, 0x9B, 0x27, 0x83, 0xA2,
    0xEC, 0x07, 0xA2, 0x8F, 0xB5, 0xC5, 0x5D, 0xF0, 0x6F, 0x4C, 0x52, 0xC9,
    0xDE, 0x2B, 0xCB, 0xF6, 0x95, 0x58, 0x17, 0x18, 0x39, 0x95, 0x49, 0x7C,
    0xEA, 0x95, 0x6A, 0xE5, 0x15, 0xD2, 0x26, 0x18, 0x98, 0xFA, 0x05, 0x10,
    0x15, 0x72, 0x8E, 0x5A, 0x8A, 0xAA, 0xC4, 0x2D, 0xAD, 0x33, 0x17, 0x0D,
    0x04, 0x50, 0x7A, 0x33, 0xA8, 0x55, 0x21, 0xAB, 0xDF, 0x1C, 0xBA, 0x64,
    0xEC, 0xFB, 0x85, 0x04, 0x58, 0xDB, 0xEF, 0x0A, 0x8A, 0xEA, 0x71, 0x57,
    0x5D, 0x06, 0x0C, 0x7D, 0xB3, 0x97, 0x0F, 0x85, 0xA6, 0xE1, 0xE4, 0xC7,
    0xAB, 0xF5, 0xAE, 0x8C, 0xDB, 0x09, 0x33, 0xD7, 0x1E, 0x8C, 0x94, 0xE0,
    0x4A, 0x25, 0x61, 0x9D, 0xCE, 0xE3, 0xD2, 0x26, 0x1A, 0xD2, 0xEE, 0x6B,
    0xF1, 0x2F, 0xFA, 0x06, 0xD9, 0x8A, 0x08, 0x64, 0xD8, 0x76, 0x02, 0x73,
    0x3E, 0xC8, 0x6A, 0x64, 0x52, 0x1F, 0x2B, 0x18, 0x17, 0x7B, 0x20, 0x0C,
    0xBB, 0xE1, 0x17, 0x57, 0x7A, 0x61, 0x5D, 0x6C, 0x77, 0x09, 0x88, 0xC0,
    0xBA, 0xD9, 0x46, 0xE2, 0x08, 0xE2, 0x4F, 0xA0, 0x74, 0xE5, 0xAB, 0x31,
    0x43, 0xDB, 0x5B, 0xFC, 0xE0, 0xFD, 0x10, 0x8E, 0x4B, 0x82, 0xD1, 0x20,
    0xA9, 0x3A, 0xD2, 0xCA, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};

bool dks_sec2_decode_verifier_b64(const char *b64, uint8_t out_verifier[DKS_SEC2_VERIFIER_LEN])
{
    if (!decode_b64_exact(b64, out_verifier, DKS_SEC2_VERIFIER_LEN)) {
        return false;
    }
    bool prefix_zero = true;
    for (size_t i = 0U; i < DKS_SEC2_VERIFIER_LEN - 1U; i++) {
        if (out_verifier[i] != 0U) {
            prefix_zero = false;
            break;
        }
    }
    if (prefix_zero && (out_verifier[DKS_SEC2_VERIFIER_LEN - 1U] == 0U ||
                        out_verifier[DKS_SEC2_VERIFIER_LEN - 1U] == 1U)) {
        memset(out_verifier, 0, DKS_SEC2_VERIFIER_LEN);
        return false;
    }
    if (memcmp(out_verifier, k_srp_n3072, DKS_SEC2_VERIFIER_LEN) >= 0) {
        memset(out_verifier, 0, DKS_SEC2_VERIFIER_LEN);
        return false;
    }
    return true;
}

static bool valid_transport(dks_sec2_transport_t t)
{
    return t == DKS_SEC2_TRANSPORT_LAN || t == DKS_SEC2_TRANSPORT_BLE;
}

static void build_effective_cred(const dks_sec2_mgr_t *mgr, dks_sec2_cred_slot_t *out)
{
    memset(out, 0, sizeof(*out));
    if (mgr->grant.active) {
        out->source = DKS_SEC2_CRED_GRANT;
        memcpy(out->salt, mgr->grant.salt, DKS_SEC2_SALT_LEN);
        memcpy(out->verifier, mgr->grant.verifier, DKS_SEC2_VERIFIER_LEN);
        snprintf(out->grant_id, sizeof(out->grant_id), "%s", mgr->grant.grant_id);
        out->generation = 0U;
    } else if (mgr->user.valid) {
        out->source = DKS_SEC2_CRED_BREAK_GLASS;
        memcpy(out->salt, mgr->user.salt, DKS_SEC2_SALT_LEN);
        memcpy(out->verifier, mgr->user.verifier, DKS_SEC2_VERIFIER_LEN);
        out->generation = mgr->user.generation;
    } else {
        out->source = DKS_SEC2_CRED_NONE;
    }
}

static void apply_pending_if_present(dks_sec2_instance_t *inst)
{
    if (inst->has_pending_cred) {
        inst->active_cred = inst->pending_cred;
        memset(&inst->pending_cred, 0, sizeof(inst->pending_cred));
        inst->has_pending_cred = false;
    }
}

static void sync_instance_cred(const dks_sec2_mgr_t *mgr, dks_sec2_instance_t *inst)
{
    dks_sec2_cred_slot_t eff;
    build_effective_cred(mgr, &eff);

    if (inst->state == DKS_SEC2_STATE_NONE || inst->state == DKS_SEC2_STATE_EXPIRED) {
        inst->active_cred = eff;
        memset(&inst->pending_cred, 0, sizeof(inst->pending_cred));
        inst->has_pending_cred = false;
    } else {
        inst->pending_cred = eff;
        inst->has_pending_cred = true;
    }
}

static void sync_all_instances_cred(dks_sec2_mgr_t *mgr)
{
    for (int i = 0; i < DKS_SEC2_TRANSPORT_COUNT; i++) {
        sync_instance_cred(mgr, &mgr->instances[i]);
    }
}

static void clear_grant(dks_sec2_mgr_t *mgr)
{
    memset(&mgr->grant, 0, sizeof(mgr->grant));
    mgr->grant.active = false;
}

void dks_sec2_mgr_init(dks_sec2_mgr_t *mgr)
{
    if (!mgr) {
        return;
    }
    memset(mgr, 0, sizeof(*mgr));
    mgr->instances[DKS_SEC2_TRANSPORT_LAN].transport = DKS_SEC2_TRANSPORT_LAN;
    mgr->instances[DKS_SEC2_TRANSPORT_BLE].transport = DKS_SEC2_TRANSPORT_BLE;
}

bool dks_sec2_set_grant(
    dks_sec2_mgr_t *mgr,
    const char *grant_id,
    const uint8_t salt[DKS_SEC2_SALT_LEN],
    const uint8_t verifier[DKS_SEC2_VERIFIER_LEN],
    uint64_t expires_uptime_s)
{
    if (!mgr || !grant_id || grant_id[0] == '\0' || strlen(grant_id) >= DKS_SEC2_GRANT_ID_MAX ||
        !salt || !verifier) {
        return false;
    }
    mgr->grant.active = true;
    snprintf(mgr->grant.grant_id, sizeof(mgr->grant.grant_id), "%s", grant_id);
    memcpy(mgr->grant.salt, salt, DKS_SEC2_SALT_LEN);
    memcpy(mgr->grant.verifier, verifier, DKS_SEC2_VERIFIER_LEN);
    mgr->grant.expires_uptime_s = expires_uptime_s;

    sync_all_instances_cred(mgr);
    return true;
}

bool dks_sec2_set_break_glass_user(
    dks_sec2_mgr_t *mgr,
    const char *username,
    const uint8_t salt[DKS_SEC2_SALT_LEN],
    const uint8_t verifier[DKS_SEC2_VERIFIER_LEN],
    uint32_t generation)
{
    if (!mgr || !username || username[0] == '\0' || strlen(username) >= DKS_SEC2_USERNAME_MAX ||
        !salt || !verifier || generation == 0U) {
        return false;
    }
    mgr->user.valid = true;
    snprintf(mgr->user.username, sizeof(mgr->user.username), "%s", username);
    memcpy(mgr->user.salt, salt, DKS_SEC2_SALT_LEN);
    memcpy(mgr->user.verifier, verifier, DKS_SEC2_VERIFIER_LEN);
    mgr->user.generation = generation;

    sync_all_instances_cred(mgr);
    return true;
}

void dks_sec2_on_ws_disconnect(dks_sec2_mgr_t *mgr)
{
    if (!mgr) {
        return;
    }
    if (mgr->grant.active) {
        clear_grant(mgr);
        sync_all_instances_cred(mgr);
    }
}

uint32_t dks_sec2_tick(dks_sec2_mgr_t *mgr, uint64_t now_s)
{
    if (!mgr) {
        return 0U;
    }
    if (mgr->grant.active && now_s >= mgr->grant.expires_uptime_s) {
        clear_grant(mgr);
        sync_all_instances_cred(mgr);
    }

    uint32_t expired_mask = 0U;
    for (int i = 0; i < DKS_SEC2_TRANSPORT_COUNT; i++) {
        dks_sec2_instance_t *inst = &mgr->instances[i];
        if ((inst->state == DKS_SEC2_STATE_HANDSHAKING ||
             inst->state == DKS_SEC2_STATE_AUTHENTICATED) &&
            now_s >= inst->last_activity_s &&
            (now_s - inst->last_activity_s) >= DKS_SEC2_IDLE_TIMEOUT_S) {
            inst->state = DKS_SEC2_STATE_EXPIRED;
            inst->cookie = 0U;
            apply_pending_if_present(inst);
            expired_mask |= (1U << (unsigned)i);
        }
    }
    return expired_mask;
}

static uint32_t rotate_cookie(uint32_t current_cookie, uint32_t next_cookie)
{
    uint32_t c = next_cookie;
    if (c == 0U) {
        c = 1U;
    }
    if (c == current_cookie) {
        c = (c == UINT32_MAX) ? 1U : (c + 1U);
    }
    return c;
}

dks_sec2_decision_t dks_sec2_eval_request(
    dks_sec2_mgr_t *mgr,
    dks_sec2_transport_t transport,
    bool cookie_present,
    uint32_t cookie_val,
    dks_sec2_msg_type_t msg_type,
    size_t payload_len,
    uint64_t now_s,
    uint32_t next_cookie)
{
    dks_sec2_decision_t d;
    memset(&d, 0, sizeof(d));
    d.action = DKS_SEC2_ACTION_REJECT;
    d.http_status = 400U;
    d.error_code = "sec2_invalid_payload";

    if (!mgr || !valid_transport(transport)) {
        return d;
    }

    /* Advance timers before evaluating the request */
    (void)dks_sec2_tick(mgr, now_s);

    dks_sec2_instance_t *inst = &mgr->instances[transport];

    /* PC-20: Lockout/backoff gate checked BEFORE any SRP6a or session work */
    if (now_s < inst->blocked_until_s) {
        d.action = DKS_SEC2_ACTION_REJECT;
        d.cookie_op = DKS_SEC2_COOKIE_NONE;
        d.http_status = 429U;
        d.error_code = "auth_locked_out";
        d.retry_after_s = (uint32_t)(inst->blocked_until_s - now_s);
        return d;
    }

    if (msg_type == DKS_SEC2_MSG_CMD0) {
        if (inst->state == DKS_SEC2_STATE_AUTHENTICATED) {
            /* Active authenticated session cannot be evicted without its matching cookie */
            if (!cookie_present || cookie_val != inst->cookie) {
                d.action = DKS_SEC2_ACTION_REJECT;
                d.cookie_op = DKS_SEC2_COOKIE_NONE;
                d.http_status = 409U;
                d.error_code = "busy";
                return d;
            }
            /* Owner starting over with matching cookie */
            uint32_t rotated = rotate_cookie(inst->cookie, next_cookie);
            apply_pending_if_present(inst);
            inst->state = DKS_SEC2_STATE_HANDSHAKING;
            inst->cookie = rotated;
            inst->last_activity_s = now_s;

            d.action = DKS_SEC2_ACTION_REPLACE_SESSION;
            d.cookie_op = DKS_SEC2_COOKIE_SET;
            d.new_cookie = rotated;
            d.http_status = 200U;
            d.error_code = NULL;
            return d;
        }

        if (inst->state == DKS_SEC2_STATE_HANDSHAKING) {
            /* Fresh Cmd0 always starts clean on unauthenticated/half-finished session */
            uint32_t rotated = rotate_cookie(inst->cookie, next_cookie);
            apply_pending_if_present(inst);
            inst->state = DKS_SEC2_STATE_HANDSHAKING;
            inst->cookie = rotated;
            inst->last_activity_s = now_s;

            d.action = DKS_SEC2_ACTION_REPLACE_SESSION;
            d.cookie_op = DKS_SEC2_COOKIE_SET;
            d.new_cookie = rotated;
            d.http_status = 200U;
            d.error_code = NULL;
            return d;
        }

        /* NONE or EXPIRED */
        uint32_t rotated = rotate_cookie(0U, next_cookie);
        apply_pending_if_present(inst);
        inst->state = DKS_SEC2_STATE_HANDSHAKING;
        inst->cookie = rotated;
        inst->last_activity_s = now_s;

        d.action = DKS_SEC2_ACTION_OPEN_SESSION;
        d.cookie_op = DKS_SEC2_COOKIE_SET;
        d.new_cookie = rotated;
        d.http_status = 200U;
        d.error_code = NULL;
        return d;
    }

    if (msg_type == DKS_SEC2_MSG_CMD1) {
        if (inst->state == DKS_SEC2_STATE_HANDSHAKING &&
            cookie_present &&
            cookie_val == inst->cookie &&
            inst->cookie != 0U) {
            inst->last_activity_s = now_s;
            d.action = DKS_SEC2_ACTION_HANDLE;
            d.cookie_op = DKS_SEC2_COOKIE_NONE;
            d.http_status = 200U;
            d.error_code = NULL;
            return d;
        }

        if (inst->state == DKS_SEC2_STATE_AUTHENTICATED &&
            cookie_present &&
            cookie_val == inst->cookie) {
            /* Unexpected CMD1 on already-authenticated session: close & clear cookie */
            inst->state = DKS_SEC2_STATE_NONE;
            inst->cookie = 0U;
            apply_pending_if_present(inst);
            d.close_protocomm = true;
        } else if (inst->state == DKS_SEC2_STATE_EXPIRED) {
            inst->state = DKS_SEC2_STATE_NONE;
            inst->cookie = 0U;
        }

        d.action = DKS_SEC2_ACTION_REJECT;
        d.cookie_op = DKS_SEC2_COOKIE_CLEAR;
        d.http_status = 401U;
        d.error_code = "sec2_session_expired";
        return d;
    }

    /* DKS_SEC2_MSG_APP_CMD */
    if (inst->state != DKS_SEC2_STATE_AUTHENTICATED ||
        !cookie_present ||
        cookie_val != inst->cookie ||
        inst->cookie == 0U) {
        if (inst->state == DKS_SEC2_STATE_EXPIRED) {
            inst->state = DKS_SEC2_STATE_NONE;
            inst->cookie = 0U;
        }
        d.action = DKS_SEC2_ACTION_REJECT;
        d.cookie_op = DKS_SEC2_COOKIE_CLEAR;
        d.http_status = 401U;
        d.error_code = "sec2_session_expired";
        return d;
    }

    /* PC-17 / security2.c:552 underflow guard BEFORE protocomm_req_handle() */
    if (payload_len < DKS_SEC2_CMD_MIN_PAYLOAD) {
        inst->state = DKS_SEC2_STATE_NONE;
        inst->cookie = 0U;
        apply_pending_if_present(inst);

        d.action = DKS_SEC2_ACTION_REJECT;
        d.cookie_op = DKS_SEC2_COOKIE_CLEAR;
        d.http_status = 400U;
        d.error_code = "sec2_invalid_payload";
        d.close_protocomm = true;
        return d;
    }

    inst->last_activity_s = now_s;
    d.action = DKS_SEC2_ACTION_HANDLE;
    d.cookie_op = DKS_SEC2_COOKIE_NONE;
    d.http_status = 200U;
    d.error_code = NULL;
    return d;
}

dks_sec2_cmd1_result_t dks_sec2_on_cmd1_result(
    dks_sec2_mgr_t *mgr,
    dks_sec2_transport_t transport,
    bool ok,
    uint64_t now_s)
{
    dks_sec2_cmd1_result_t res;
    memset(&res, 0, sizeof(res));

    if (!mgr || !valid_transport(transport)) {
        res.http_status = 401U;
        res.error_code = "sec2_auth_failed";
        res.cookie_op = DKS_SEC2_COOKIE_CLEAR;
        return res;
    }

    dks_sec2_instance_t *inst = &mgr->instances[transport];

    if (ok) {
        if (inst->active_cred.source == DKS_SEC2_CRED_GRANT) {
            if (!mgr->grant.active ||
                now_s >= mgr->grant.expires_uptime_s ||
                strcmp(mgr->grant.grant_id, inst->active_cred.grant_id) != 0) {
                inst->state = DKS_SEC2_STATE_NONE;
                inst->cookie = 0U;
                apply_pending_if_present(inst);
                res.authenticated = false;
                res.http_status = 401U;
                res.error_code = "sec2_auth_failed";
                res.cookie_op = DKS_SEC2_COOKIE_CLEAR;
                return res;
            }
        } else if (inst->active_cred.source == DKS_SEC2_CRED_BREAK_GLASS) {
            if (!mgr->user.valid || mgr->user.generation != inst->active_cred.generation) {
                inst->state = DKS_SEC2_STATE_NONE;
                inst->cookie = 0U;
                apply_pending_if_present(inst);
                res.authenticated = false;
                res.http_status = 401U;
                res.error_code = "sec2_auth_failed";
                res.cookie_op = DKS_SEC2_COOKIE_CLEAR;
                return res;
            }
        }

        inst->state = DKS_SEC2_STATE_AUTHENTICATED;
        inst->last_activity_s = now_s;
        inst->fail_count = 0U;
        inst->blocked_until_s = 0U;

        if (inst->active_cred.source == DKS_SEC2_CRED_GRANT) {
            res.consumed_grant = true;
            clear_grant(mgr);
            sync_all_instances_cred(mgr);
        }

        res.authenticated = true;
        res.http_status = 200U;
        res.error_code = NULL;
        res.cookie_op = DKS_SEC2_COOKIE_NONE;
        return res;
    }

    /* Failed Cmd1: close session, clear cookie, apply deferred cred, increment transport counter */
    inst->state = DKS_SEC2_STATE_NONE;
    inst->cookie = 0U;
    apply_pending_if_present(inst);

    inst->fail_count++;
    uint32_t backoff_s = 0U;
    if (inst->fail_count >= DKS_SEC2_LOCKOUT_THRESHOLD) {
        backoff_s = DKS_SEC2_LOCKOUT_S;
    } else {
        backoff_s = (uint32_t)(1U << (inst->fail_count - 1U));
    }
    inst->blocked_until_s = now_s + (uint64_t)backoff_s;

    res.authenticated = false;
    res.http_status = 401U;
    res.error_code = "sec2_auth_failed";
    res.cookie_op = DKS_SEC2_COOKIE_CLEAR;
    res.fail_count = inst->fail_count;
    res.backoff_s = backoff_s;
    return res;
}

void dks_sec2_close_session(dks_sec2_mgr_t *mgr, dks_sec2_transport_t transport)
{
    if (!mgr || !valid_transport(transport)) {
        return;
    }
    dks_sec2_instance_t *inst = &mgr->instances[transport];
    inst->state = DKS_SEC2_STATE_NONE;
    inst->cookie = 0U;
    apply_pending_if_present(inst);
}

const dks_sec2_cred_slot_t *dks_sec2_get_active_cred(
    const dks_sec2_mgr_t *mgr,
    dks_sec2_transport_t transport)
{
    if (!mgr || !valid_transport(transport)) {
        return NULL;
    }
    return &mgr->instances[transport].active_cred;
}

static bool pb_read_varint(const uint8_t *buf, size_t len, size_t *pos, uint64_t *out)
{
    uint64_t v = 0;
    unsigned shift = 0;
    while (*pos < len && shift < 64U) {
        uint8_t b = buf[(*pos)++];
        v |= (uint64_t)(b & 0x7FU) << shift;
        if ((b & 0x80U) == 0U) {
            *out = v;
            return true;
        }
        shift += 7U;
    }
    return false;
}

/* Skip one field body of wire type 0 (varint), 1 (64-bit), 2 (len-delimited) or 5 (32-bit). */
static bool pb_skip_field(const uint8_t *buf, size_t len, size_t *pos, uint32_t wire_type)
{
    uint64_t v = 0;
    switch (wire_type) {
    case 0:
        return pb_read_varint(buf, len, pos, &v);
    case 1:
        if (len - *pos < 8U) {
            return false;
        }
        *pos += 8U;
        return true;
    case 2:
        if (!pb_read_varint(buf, len, pos, &v) || v > (uint64_t)(len - *pos)) {
            return false;
        }
        *pos += (size_t)v;
        return true;
    case 5:
        if (len - *pos < 4U) {
            return false;
        }
        *pos += 4U;
        return true;
    default:
        return false;
    }
}

bool dks_sec2_classify_session_msg(const uint8_t *buf, size_t len, dks_sec2_msg_type_t *out_type)
{
    if (!buf || !out_type) {
        return false;
    }
    size_t pos = 0U;
    const uint8_t *s2 = NULL;
    size_t s2_len = 0U;

    while (pos < len) {
        uint64_t tag = 0U;
        if (!pb_read_varint(buf, len, &pos, &tag)) {
            return false;
        }
        uint32_t field = (uint32_t)(tag >> 3);
        uint32_t wt = (uint32_t)(tag & 0x07U);
        if (field == 12U && wt == 2U) {
            uint64_t flen = 0U;
            if (!pb_read_varint(buf, len, &pos, &flen) || flen > (uint64_t)(len - pos)) {
                return false;
            }
            s2 = buf + pos;
            s2_len = (size_t)flen;
            pos += s2_len;
        } else if (!pb_skip_field(buf, len, &pos, wt)) {
            return false;
        }
    }
    if (!s2) {
        return false;
    }

    size_t sp = 0U;
    uint64_t msg_val = 0U;
    bool has_sc0 = false;
    bool has_sc1 = false;
    while (sp < s2_len) {
        uint64_t tag = 0U;
        if (!pb_read_varint(s2, s2_len, &sp, &tag)) {
            return false;
        }
        uint32_t field = (uint32_t)(tag >> 3);
        uint32_t wt = (uint32_t)(tag & 0x07U);
        if (field == 1U && wt == 0U) {
            if (!pb_read_varint(s2, s2_len, &sp, &msg_val)) {
                return false;
            }
            continue;
        }
        if (field == 20U && wt == 2U) {
            has_sc0 = true;
        } else if (field == 22U && wt == 2U) {
            has_sc1 = true;
        }
        if (!pb_skip_field(s2, s2_len, &sp, wt)) {
            return false;
        }
    }

    if (msg_val == 0U && has_sc0) {
        *out_type = DKS_SEC2_MSG_CMD0;
        return true;
    }
    if (msg_val == 2U && has_sc1) {
        *out_type = DKS_SEC2_MSG_CMD1;
        return true;
    }
    return false;
}

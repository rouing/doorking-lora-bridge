#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "dks_admin_req.h"
#include "dks_at_grammar.h"
#include "dks_at_profile.h"
#include "dks_console_menu.h"
#include "dks_proto_msg.h"
#include "dks_sec2_session.h"
#include "dks_url_host.h"

static char *dup_cstr(const uint8_t *data, size_t len)
{
    char *s = (char *)malloc(len + 1U);
    if (s == NULL) {
        return NULL;
    }
    if (len > 0U) {
        memcpy(s, data, len);
    }
    s[len] = '\0';
    return s;
}

static void fuzz_proto(const uint8_t *payload, size_t len)
{
    char *str = dup_cstr(payload, len);
    if (str == NULL) {
        return;
    }

    (void)dks_json_check_depth_len(str, len, 16U);

    dks_console_auth_challenge_t challenge;
    (void)dks_proto_parse_console_auth_challenge(str, &challenge);

    dks_console_auth_result_t auth_res;
    (void)dks_proto_parse_console_auth_result(str, &auth_res);

    dks_console_gate_assign_result_t assign_res;
    (void)dks_proto_parse_console_gate_assign_result(str, &assign_res);

    char sanitized[128];
    (void)dks_display_sanitize(str, sanitized, sizeof(sanitized));

    cJSON *root = cJSON_ParseWithLength(str, len);
    if (root != NULL) {
        uint32_t u32_val = 0U;
        uint32_t sid = 0U;
        (void)dks_proto_parse_u32(root, &u32_val);
        (void)dks_proto_parse_session_id(root, &sid);
        cJSON_Delete(root);
    }

    free(str);
}

static void fuzz_admin_req(const uint8_t *payload, size_t len)
{
    dks_admin_req_t req;
    dks_admin_parse_err_t err;
    (void)dks_admin_parse_request((const char *)payload, len, &req, &err);
}

static void fuzz_at_grammar(const uint8_t *payload, size_t len)
{
    char *str = dup_cstr(payload, len);
    if (str == NULL) {
        return;
    }

    char norm[DKS_AT_CMD_MAX_LEN + 1U];
    uint32_t timeout_ms = 0U;
    (void)dks_at_validate_cmd(
        str,
        dks_at_profile_default(),
        norm,
        sizeof(norm),
        &timeout_ms);

    free(str);
}

static void fuzz_url_host(const uint8_t *payload, size_t len)
{
    char *str = dup_cstr(payload, len);
    if (str == NULL) {
        return;
    }

    dks_wss_url_t parsed;
    (void)dks_url_parse_wss(str, &parsed);

    char host[DKS_URL_HOST_MAX];
    (void)dks_url_signed_host(str, host, sizeof(host));

    free(str);
}

static void fuzz_sec2(const uint8_t *payload, size_t len)
{
    char *str = dup_cstr(payload, len);
    if (str == NULL) {
        return;
    }

    uint8_t salt[DKS_SEC2_SALT_LEN];
    uint8_t verifier[DKS_SEC2_VERIFIER_LEN];
    (void)dks_sec2_decode_salt_b64(str, salt);
    (void)dks_sec2_decode_verifier_b64(str, verifier);

    dks_sec2_mgr_t mgr;
    dks_sec2_mgr_init(&mgr);
    if (len >= 4U) {
        dks_sec2_transport_t tr = (dks_sec2_transport_t)(payload[0] % DKS_SEC2_TRANSPORT_COUNT);
        bool cookie_present = (payload[1] & 1U) != 0U;
        dks_sec2_msg_type_t msg_type = (dks_sec2_msg_type_t)(payload[2] % 4U);
        uint32_t cookie_val = (uint32_t)payload[3];
        (void)dks_sec2_eval_request(
            &mgr,
            tr,
            cookie_present,
            cookie_val,
            msg_type,
            len,
            100U,
            0x12345678U);
        (void)dks_sec2_on_cmd1_result(&mgr, tr, (payload[1] & 2U) != 0U, 101U);
        dks_sec2_close_session(&mgr, tr);
    }

    free(str);
}

static void fuzz_console_menu(const uint8_t *payload, size_t len)
{
    dks_menu_parser_t parser;
    dks_menu_parser_init(&parser);
    for (size_t i = 0U; i < len; i++) {
        (void)dks_menu_parser_feed(&parser, payload[i], (uint64_t)i * 10ULL);
    }
    (void)dks_menu_parser_tick(&parser, (uint64_t)len * 10ULL + DKS_MENU_ESC_TIMEOUT_MS);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (data == NULL || size < 1U) {
        return 0;
    }

    const uint8_t selector = data[0] % 6U;
    const uint8_t *payload = data + 1U;
    const size_t payload_len = size - 1U;

    switch (selector) {
    case 0U:
        fuzz_proto(payload, payload_len);
        break;
    case 1U:
        fuzz_admin_req(payload, payload_len);
        break;
    case 2U:
        fuzz_at_grammar(payload, payload_len);
        break;
    case 3U:
        fuzz_url_host(payload, payload_len);
        break;
    case 4U:
        fuzz_sec2(payload, payload_len);
        break;
    case 5U:
    default:
        fuzz_console_menu(payload, payload_len);
        break;
    }

    return 0;
}

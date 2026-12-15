#include "dks_admin_req.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dks_at_grammar.h"
#include "dks_cfg_validate.h"
#include "dks_proto_msg.h"
#include "dks_url_host.h"

static void set_err(dks_admin_parse_err_t *err, const char *code, const char *field, int index)
{
    if (!err) {
        return;
    }
    snprintf(err->code, sizeof(err->code), "%s", code ? code : "");
    snprintf(err->field, sizeof(err->field), "%s", field ? field : "");
    err->index = index;
}

static bool parse_i32_pos(const cJSON *item, int32_t *out)
{
    if (!item || !cJSON_IsNumber(item)) {
        return false;
    }
    double d = item->valuedouble;
    if (!(d >= 1.0 && d <= 2147483647.0)) {
        return false;
    }
    int32_t v = (int32_t)d;
    if ((double)v != d) {
        return false;
    }
    if (out) {
        *out = v;
    }
    return true;
}

static bool copy_ipv4_field(const cJSON *root, const char *key, bool *has_out, char *dst, size_t dst_cap,
                            bool allow_empty, dks_admin_parse_err_t *err)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!item) {
        return true;
    }
    if (!cJSON_IsString(item) || !item->valuestring || strlen(item->valuestring) >= dst_cap ||
        (!(allow_empty && item->valuestring[0] == '\0') && !dks_ipv4_parse(item->valuestring, NULL))) {
        set_err(err, "invalid_field", key, -1);
        return false;
    }
    snprintf(dst, dst_cap, "%s", item->valuestring);
    *has_out = true;
    return true;
}

static bool parse_config_set(const cJSON *root, dks_admin_req_t *out, dks_admin_parse_err_t *err)
{
    const cJSON *hostname = cJSON_GetObjectItemCaseSensitive(root, "hostname");
    if (hostname) {
        if (!cJSON_IsString(hostname) || !hostname->valuestring ||
            !dks_hostname_valid(hostname->valuestring)) {
            set_err(err, "invalid_field", "hostname", -1);
            return false;
        }
        snprintf(out->hostname, sizeof(out->hostname), "%s", hostname->valuestring);
        out->has_hostname = true;
    }

    const cJSON *eth_static = cJSON_GetObjectItemCaseSensitive(root, "ethUseStatic");
    if (eth_static) {
        if (!cJSON_IsBool(eth_static)) {
            set_err(err, "invalid_field", "ethUseStatic", -1);
            return false;
        }
        out->has_eth_use_static = true;
        out->eth_use_static = cJSON_IsTrue(eth_static);
    }

    if (!copy_ipv4_field(root, "ethIp", &out->has_eth_ip, out->eth_ip, sizeof(out->eth_ip), false, err) ||
        !copy_ipv4_field(root, "ethNetmask", &out->has_eth_netmask, out->eth_netmask, sizeof(out->eth_netmask), false, err) ||
        !copy_ipv4_field(root, "ethGateway", &out->has_eth_gateway, out->eth_gateway, sizeof(out->eth_gateway), true, err) ||
        !copy_ipv4_field(root, "ethDns", &out->has_eth_dns, out->eth_dns, sizeof(out->eth_dns), true, err)) {
        return false;
    }

    const cJSON *server_url = cJSON_GetObjectItemCaseSensitive(root, "serverUrl");
    if (server_url) {
        if (!cJSON_IsString(server_url) || !server_url->valuestring ||
            strlen(server_url->valuestring) >= DKS_ADMIN_SERVER_URL_MAX ||
            !dks_url_is_valid_wss(server_url->valuestring)) {
            set_err(err, "invalid_field", "serverUrl", -1);
            return false;
        }
        snprintf(out->server_url, sizeof(out->server_url), "%s", server_url->valuestring);
        out->has_server_url = true;
    }

    return true;
}

static bool parse_radio_at(const cJSON *root, const dks_at_profile_t *profile,
                           dks_admin_req_t *out, dks_admin_parse_err_t *err)
{
    const cJSON *cmds = cJSON_GetObjectItemCaseSensitive(root, "commands");
    if (!cmds || !cJSON_IsArray(cmds)) {
        set_err(err, "invalid_field", "commands", -1);
        return false;
    }

    int count = cJSON_GetArraySize(cmds);
    if (count < 1 || count > (int)DKS_ADMIN_MAX_RADIO_CMDS) {
        set_err(err, "invalid_field", "commands", -1);
        return false;
    }

    const char *raw_ptrs[DKS_ADMIN_MAX_RADIO_CMDS] = {0};
    for (int i = 0; i < count; i++) {
        const cJSON *el = cJSON_GetArrayItem(cmds, i);
        if (!el || !cJSON_IsString(el) || !el->valuestring ||
            strlen(el->valuestring) > DKS_ADMIN_MAX_RADIO_CMD_LEN) {
            set_err(err, "radio_command_rejected", "", i);
            return false;
        }
        raw_ptrs[i] = el->valuestring;
        if (!dks_at_validate_cmd(el->valuestring, profile,
                                 out->cmds[i], sizeof(out->cmds[i]), NULL)) {
            set_err(err, "radio_command_rejected", "", i);
            return false;
        }
    }

    size_t bad_idx = 0U;
    if (!dks_at_check_budget(raw_ptrs, (size_t)count, profile, &bad_idx)) {
        set_err(err, "radio_command_rejected", "", (int)bad_idx);
        return false;
    }

    out->cmd_count = (size_t)count;
    return true;
}

static bool parse_logs_get(const cJSON *root, dks_admin_req_t *out, dks_admin_parse_err_t *err)
{
    out->since = 0U;
    out->max = 1024U;

    const cJSON *since = cJSON_GetObjectItemCaseSensitive(root, "since");
    if (since) {
        uint32_t v = 0U;
        if (!dks_proto_parse_u32(since, &v)) {
            set_err(err, "invalid_field", "since", -1);
            return false;
        }
        out->since = v;
    }

    const cJSON *max_item = cJSON_GetObjectItemCaseSensitive(root, "max");
    if (max_item) {
        uint32_t v = 0U;
        if (!dks_proto_parse_u32(max_item, &v) || v < 1U || v > DKS_ADMIN_MAX_LOGS_LEN) {
            set_err(err, "invalid_field", "max", -1);
            return false;
        }
        out->max = (uint16_t)v;
    }

    return true;
}

static bool parse_e220_u(const cJSON *root, const char *name, uint32_t max, uint32_t *dst,
                         dks_admin_parse_err_t *err)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name);
    uint32_t v = 0U;
    if (!item || !dks_proto_parse_u32(item, &v) || v > max) {
        set_err(err, "invalid_field", name, -1);
        return false;
    }
    *dst = v;
    return true;
}

static bool parse_e220_b(const cJSON *root, const char *name, bool *dst, dks_admin_parse_err_t *err)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name);
    if (!item || !cJSON_IsBool(item)) {
        set_err(err, "invalid_field", name, -1);
        return false;
    }
    *dst = cJSON_IsTrue(item);
    return true;
}

static bool parse_e220_write(const cJSON *root, dks_admin_req_t *out, dks_admin_parse_err_t *err)
{
    dks_e220_cfg_t *c = &out->e220;
    memset(c, 0, sizeof(*c));
    uint32_t v = 0U;

    if (!parse_e220_u(root, "address", 65535U, &v, err)) { return false; }
    c->address = (uint16_t)v;
    if (!parse_e220_u(root, "baudIdx", 7U, &v, err)) { return false; }
    c->baud_idx = (uint8_t)v;
    if (!parse_e220_u(root, "parityIdx", 3U, &v, err)) { return false; }
    c->parity_idx = (uint8_t)v;
    if (!parse_e220_u(root, "airRateIdx", 7U, &v, err)) { return false; }
    c->air_rate_idx = (uint8_t)v;
    if (!parse_e220_u(root, "packetSizeIdx", 3U, &v, err)) { return false; }
    c->packet_size_idx = (uint8_t)v;
    if (!parse_e220_u(root, "powerIdx", 3U, &v, err)) { return false; }
    c->power_idx = (uint8_t)v;
    if (!parse_e220_u(root, "channel", 255U, &v, err)) { return false; }
    c->channel = (uint8_t)v;
    if (!parse_e220_u(root, "worCycleIdx", 7U, &v, err)) { return false; }
    c->wor_cycle_idx = (uint8_t)v;
    if (!parse_e220_b(root, "channelRssi", &c->channel_rssi, err) ||
        !parse_e220_b(root, "rssiByte", &c->rssi_byte, err) ||
        !parse_e220_b(root, "fixedMode", &c->fixed_mode, err) ||
        !parse_e220_b(root, "lbt", &c->lbt, err) ||
        !parse_e220_b(root, "worTx", &c->wor_tx, err)) {
        return false;
    }

    const cJSON *key = cJSON_GetObjectItemCaseSensitive(root, "key");
    out->e220_preserve_key = (key == NULL);
    if (key) {
        if (!dks_proto_parse_u32(key, &v) || v > 65535U) {
            set_err(err, "invalid_field", "key", -1);
            return false;
        }
        c->key = (uint16_t)v;
    }
    return true;
}

static bool is_printable_ascii_str(const char *s, size_t min_len, size_t max_len)
{
    if (!s) {
        return false;
    }
    size_t len = strlen(s);
    if (len < min_len || len > max_len) {
        return false;
    }
    for (size_t i = 0U; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20U || c > 0x7EU) {
            return false;
        }
    }
    return true;
}

static bool parse_sec2_crypto_fields(const cJSON *root, dks_admin_req_t *out, dks_admin_parse_err_t *err)
{
    const cJSON *salt_item = cJSON_GetObjectItemCaseSensitive(root, "saltB64");
    if (!salt_item || !cJSON_IsString(salt_item) || !salt_item->valuestring ||
        !dks_sec2_decode_salt_b64(salt_item->valuestring, out->sec2_salt)) {
        set_err(err, "invalid_sec2_params", "saltB64", -1);
        return false;
    }

    const cJSON *ver_item = cJSON_GetObjectItemCaseSensitive(root, "verifierB64");
    if (!ver_item || !cJSON_IsString(ver_item) || !ver_item->valuestring ||
        !dks_sec2_decode_verifier_b64(ver_item->valuestring, out->sec2_verifier)) {
        set_err(err, "invalid_sec2_params", "verifierB64", -1);
        return false;
    }

    return true;
}

static bool parse_local_auth_grant(const cJSON *root, dks_admin_req_t *out, dks_admin_parse_err_t *err)
{
    const cJSON *gid = cJSON_GetObjectItemCaseSensitive(root, "grantId");
    if (!gid || !cJSON_IsString(gid) || !gid->valuestring ||
        !is_printable_ascii_str(gid->valuestring, 1U, DKS_SEC2_GRANT_ID_MAX - 1U)) {
        set_err(err, "invalid_field", "grantId", -1);
        return false;
    }
    snprintf(out->grant_id, sizeof(out->grant_id), "%s", gid->valuestring);

    if (!parse_sec2_crypto_fields(root, out, err)) {
        return false;
    }

    out->ttl_s = DKS_ADMIN_SEC2_TTL_DEFAULT;
    const cJSON *ttl = cJSON_GetObjectItemCaseSensitive(root, "ttlS");
    if (ttl) {
        uint32_t v = 0U;
        if (!dks_proto_parse_u32(ttl, &v) ||
            v < DKS_ADMIN_SEC2_TTL_MIN || v > DKS_ADMIN_SEC2_TTL_MAX) {
            set_err(err, "invalid_field", "ttlS", -1);
            return false;
        }
        out->ttl_s = v;
    }

    return true;
}

static bool parse_local_user_set(const cJSON *root, dks_admin_req_t *out, dks_admin_parse_err_t *err)
{
    const cJSON *uname = cJSON_GetObjectItemCaseSensitive(root, "username");
    if (!uname || !cJSON_IsString(uname) || !uname->valuestring ||
        !is_printable_ascii_str(uname->valuestring, 1U, DKS_SEC2_USERNAME_MAX - 1U)) {
        set_err(err, "invalid_field", "username", -1);
        return false;
    }
    snprintf(out->username, sizeof(out->username), "%s", uname->valuestring);

    if (!parse_sec2_crypto_fields(root, out, err)) {
        return false;
    }

    const cJSON *gen = cJSON_GetObjectItemCaseSensitive(root, "generation");
    uint32_t v = 0U;
    if (!gen || !dks_proto_parse_u32(gen, &v) || v == 0U) {
        set_err(err, "invalid_sec2_params", "generation", -1);
        return false;
    }
    out->generation = v;

    return true;
}

static bool is_non_ws_ascii_str(const char *s, size_t min_len, size_t max_len)
{
    if (!s) {
        return false;
    }
    size_t len = strlen(s);
    if (len < min_len || len > max_len) {
        return false;
    }
    for (size_t i = 0U; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c <= 0x20U || c > 0x7EU) {
            return false;
        }
    }
    return true;
}

static bool parse_ota_start(const cJSON *root, dks_admin_req_t *out, dks_admin_parse_err_t *err)
{
    if (cJSON_GetObjectItemCaseSensitive(root, "url") != NULL) {
        set_err(err, "invalid_field", "url", -1);
        return false;
    }
    if (cJSON_GetObjectItemCaseSensitive(root, "urlPath") != NULL) {
        set_err(err, "invalid_field", "urlPath", -1);
        return false;
    }

    const cJSON *bv = cJSON_GetObjectItemCaseSensitive(root, "boardVariant");
    if (!bv || !cJSON_IsString(bv) || !bv->valuestring ||
        !dks_ota_is_valid_variant(bv->valuestring)) {
        set_err(err, "invalid_field", "boardVariant", -1);
        return false;
    }
    snprintf(out->ota_board_variant, sizeof(out->ota_board_variant), "%s", bv->valuestring);

    const cJSON *rid = cJSON_GetObjectItemCaseSensitive(root, "releaseId");
    if (!rid || !cJSON_IsString(rid) || !rid->valuestring ||
        !dks_ota_is_valid_release_id(rid->valuestring)) {
        set_err(err, "ota_invalid_release", "releaseId", -1);
        return false;
    }
    snprintf(out->ota_release_id, sizeof(out->ota_release_id), "%s", rid->valuestring);
    out->has_ota_release_id = true;

    const cJSON *ver = cJSON_GetObjectItemCaseSensitive(root, "version");
    if (!ver || !cJSON_IsString(ver) || !ver->valuestring ||
        !is_printable_ascii_str(ver->valuestring, 1U, DKS_OTA_VERSION_MAX - 1U)) {
        set_err(err, "invalid_field", "version", -1);
        return false;
    }
    snprintf(out->ota_version, sizeof(out->ota_version), "%s", ver->valuestring);

    const cJSON *sha = cJSON_GetObjectItemCaseSensitive(root, "sha256");
    if (!sha || !cJSON_IsString(sha) || !sha->valuestring ||
        !dks_ota_is_valid_sha256_hex(sha->valuestring)) {
        set_err(err, "invalid_field", "sha256", -1);
        return false;
    }
    snprintf(out->ota_sha256, sizeof(out->ota_sha256), "%s", sha->valuestring);

    const cJSON *size_item = cJSON_GetObjectItemCaseSensitive(root, "size");
    uint32_t size_val = 0U;
    if (!size_item || !dks_proto_parse_u32(size_item, &size_val) ||
        !dks_ota_is_valid_size(size_val, DKS_OTA_MAX_PARTITION_SIZE)) {
        set_err(err, "invalid_field", "size", -1);
        return false;
    }
    out->ota_size = size_val;

    const cJSON *tok = cJSON_GetObjectItemCaseSensitive(root, "otaToken");
    if (!tok || !cJSON_IsString(tok) || !tok->valuestring ||
        !is_non_ws_ascii_str(tok->valuestring, 1U, DKS_OTA_TOKEN_MAX - 1U)) {
        set_err(err, "invalid_field", "otaToken", -1);
        return false;
    }
    snprintf(out->ota_token, sizeof(out->ota_token), "%s", tok->valuestring);

    const cJSON *pq = cJSON_GetObjectItemCaseSensitive(root, "pqSig");
    if (pq) {
        if (!dks_ota_validate_pq_sig(pq,
                                     out->ota_pq_alg, sizeof(out->ota_pq_alg),
                                     out->ota_pq_key_id, sizeof(out->ota_pq_key_id),
                                     out->ota_pq_sig_b64, sizeof(out->ota_pq_sig_b64))) {
            set_err(err, "invalid_field", "pqSig", -1);
            return false;
        }
        out->has_pq_sig = true;
    }

    return true;
}

static bool parse_ota_abort(const cJSON *root, dks_admin_req_t *out, dks_admin_parse_err_t *err)
{
    const cJSON *rid = cJSON_GetObjectItemCaseSensitive(root, "releaseId");
    if (rid && !cJSON_IsNull(rid)) {
        if (!cJSON_IsString(rid) || !rid->valuestring ||
            !dks_ota_is_valid_release_id(rid->valuestring)) {
            set_err(err, "ota_invalid_release", "releaseId", -1);
            return false;
        }
        snprintf(out->ota_release_id, sizeof(out->ota_release_id), "%s", rid->valuestring);
        out->has_ota_release_id = true;
    }
    return true;
}

bool dks_admin_parse_request(
    const char *json,
    size_t len,
    dks_admin_req_t *out,
    dks_admin_parse_err_t *err)
{
    return dks_admin_parse_request_with_profile(json, len, dks_at_profile_default(), out, err);
}

bool dks_admin_parse_request_with_profile(
    const char *json,
    size_t len,
    const dks_at_profile_t *profile,
    dks_admin_req_t *out,
    dks_admin_parse_err_t *err)
{
    if (out) {
        memset(out, 0, sizeof(*out));
    }
    set_err(err, "", "", -1);

    if (!json || !out || len == 0U || len > DKS_ADMIN_MAX_BYTES) {
        set_err(err, "invalid_request", "", -1);
        return false;
    }
    if (!dks_json_check_depth_len(json, len, 16U)) {
        set_err(err, "invalid_request", "", -1);
        return false;
    }

    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        set_err(err, "invalid_request", "", -1);
        return false;
    }

    const cJSON *type_item = cJSON_GetObjectItemCaseSensitive(root, "type");
    if (!type_item || !cJSON_IsString(type_item) || !type_item->valuestring ||
        strcmp(type_item->valuestring, "admin") != 0) {
        cJSON_Delete(root);
        set_err(err, "invalid_request", "", -1);
        return false;
    }

    const cJSON *id_item = cJSON_GetObjectItemCaseSensitive(root, "id");
    int32_t id = 0;
    if (!parse_i32_pos(id_item, &id)) {
        cJSON_Delete(root);
        set_err(err, "invalid_request", "", -1);
        return false;
    }
    out->id = id;

    const cJSON *op_item = cJSON_GetObjectItemCaseSensitive(root, "op");
    if (!op_item || !cJSON_IsString(op_item) || !op_item->valuestring ||
        op_item->valuestring[0] == '\0') {
        cJSON_Delete(root);
        set_err(err, "invalid_request", "", -1);
        return false;
    }

    const char *op_str = op_item->valuestring;
    if (strcmp(op_str, "status_get") == 0) {
        out->op = DKS_ADMIN_OP_STATUS_GET;
    } else if (strcmp(op_str, "config_get") == 0) {
        out->op = DKS_ADMIN_OP_CONFIG_GET;
    } else if (strcmp(op_str, "config_set") == 0) {
        out->op = DKS_ADMIN_OP_CONFIG_SET;
    } else if (strcmp(op_str, "radio_at") == 0) {
        out->op = DKS_ADMIN_OP_RADIO_AT;
    } else if (strcmp(op_str, "radio_recover") == 0) {
        out->op = DKS_ADMIN_OP_RADIO_RECOVER;
    } else if (strcmp(op_str, "restart") == 0) {
        out->op = DKS_ADMIN_OP_RESTART;
    } else if (strcmp(op_str, "logs_get") == 0) {
        out->op = DKS_ADMIN_OP_LOGS_GET;
    } else if (strcmp(op_str, "local_auth_grant") == 0) {
        out->op = DKS_ADMIN_OP_LOCAL_AUTH_GRANT;
    } else if (strcmp(op_str, "local_user_set") == 0) {
        out->op = DKS_ADMIN_OP_LOCAL_USER_SET;
    } else if (strcmp(op_str, "ota_start") == 0) {
        out->op = DKS_ADMIN_OP_OTA_START;
    } else if (strcmp(op_str, "ota_status") == 0) {
        out->op = DKS_ADMIN_OP_OTA_STATUS;
    } else if (strcmp(op_str, "ota_abort") == 0) {
        out->op = DKS_ADMIN_OP_OTA_ABORT;
    } else if (strcmp(op_str, "e220_read") == 0) {
        out->op = DKS_ADMIN_OP_E220_READ;
    } else if (strcmp(op_str, "e220_write") == 0) {
        out->op = DKS_ADMIN_OP_E220_WRITE;
    } else {
        cJSON_Delete(root);
        set_err(err, "unknown_op", "", -1);
        return false;
    }

    bool ok = true;
    switch (out->op) {
    case DKS_ADMIN_OP_CONFIG_SET:
        ok = parse_config_set(root, out, err);
        break;
    case DKS_ADMIN_OP_RADIO_AT:
        ok = parse_radio_at(root, profile, out, err);
        break;
    case DKS_ADMIN_OP_LOGS_GET:
        ok = parse_logs_get(root, out, err);
        break;
    case DKS_ADMIN_OP_LOCAL_AUTH_GRANT:
        ok = parse_local_auth_grant(root, out, err);
        break;
    case DKS_ADMIN_OP_LOCAL_USER_SET:
        ok = parse_local_user_set(root, out, err);
        break;
    case DKS_ADMIN_OP_OTA_START:
        ok = parse_ota_start(root, out, err);
        break;
    case DKS_ADMIN_OP_OTA_ABORT:
        ok = parse_ota_abort(root, out, err);
        break;
    case DKS_ADMIN_OP_E220_WRITE:
        ok = parse_e220_write(root, out, err);
        break;
    case DKS_ADMIN_OP_STATUS_GET:
    case DKS_ADMIN_OP_CONFIG_GET:
    case DKS_ADMIN_OP_RADIO_RECOVER:
    case DKS_ADMIN_OP_E220_READ:
    case DKS_ADMIN_OP_RESTART:
    case DKS_ADMIN_OP_OTA_STATUS:
    default:
        ok = true;
        break;
    }

    cJSON_Delete(root);
    return ok;
}

bool dks_admin_op_requires_no_session(dks_admin_op_t op)
{
    switch (op) {
    case DKS_ADMIN_OP_CONFIG_SET:
    case DKS_ADMIN_OP_RADIO_AT:
    case DKS_ADMIN_OP_RADIO_RECOVER:
    case DKS_ADMIN_OP_E220_READ:
    case DKS_ADMIN_OP_E220_WRITE:
    case DKS_ADMIN_OP_RESTART:
    case DKS_ADMIN_OP_OTA_START:
        return true;
    default:
        return false;
    }
}

bool dks_admin_build_error(
    int32_t id,
    const char *error,
    const char *field,
    int index,
    char *out,
    size_t out_cap)
{
    if (!error || error[0] == '\0' || !out || out_cap == 0U) {
        return false;
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return false;
    }
    if (!cJSON_AddStringToObject(root, "type", "admin_result") ||
        !cJSON_AddNumberToObject(root, "id", (double)id) ||
        !cJSON_AddBoolToObject(root, "ok", 0) ||
        !cJSON_AddStringToObject(root, "error", error)) {
        cJSON_Delete(root);
        return false;
    }
    if (field && field[0] != '\0') {
        if (!cJSON_AddStringToObject(root, "field", field)) {
            cJSON_Delete(root);
            return false;
        }
    }
    if (index >= 0) {
        if (!cJSON_AddNumberToObject(root, "index", (double)index)) {
            cJSON_Delete(root);
            return false;
        }
    }

    bool ok = dks_admin_serialize_trimmed(root, out, out_cap);
    cJSON_Delete(root);
    return ok;
}

static size_t clamp_utf8_prefix(const char *s, size_t max_len)
{
    size_t len = strlen(s);
    if (max_len >= len) {
        return len;
    }
    size_t n = max_len;
    while (n > 0U && (((unsigned char)s[n] & 0xC0U) == 0x80U)) {
        n--;
    }
    return n;
}

static bool serialize_check_fit(cJSON *root, char *out, size_t limit)
{
    char *s = cJSON_PrintUnformatted(root);
    if (!s) {
        return false;
    }
    size_t slen = strlen(s);
    if (slen <= limit) {
        memcpy(out, s, slen + 1U);
        cJSON_free(s);
        return true;
    }
    cJSON_free(s);
    return false;
}

bool dks_admin_serialize_trimmed(cJSON *root, char *out, size_t out_cap)
{
    if (!root || !out || out_cap == 0U) {
        return false;
    }
    out[0] = '\0';

    size_t max_cap = out_cap < (DKS_ADMIN_MAX_BYTES + 1U) ? out_cap : (DKS_ADMIN_MAX_BYTES + 1U);
    size_t limit = max_cap - 1U;

    if (serialize_check_fit(root, out, limit)) {
        return true;
    }

    /* Try trimming "text" field if present */
    cJSON *text_item = cJSON_GetObjectItemCaseSensitive(root, "text");
    if (text_item && cJSON_IsString(text_item) && text_item->valuestring) {
        size_t orig_len = strlen(text_item->valuestring);
        char *orig = (char *)malloc(orig_len + 1U);
        if (!orig) {
            return false;
        }
        memcpy(orig, text_item->valuestring, orig_len + 1U);

        size_t lo = 0U;
        size_t hi = orig_len;
        size_t best = 0U;
        bool found = false;

        while (lo <= hi) {
            size_t mid = lo + (hi - lo) / 2U;
            size_t cut = clamp_utf8_prefix(orig, mid);
            char saved = orig[cut];
            orig[cut] = '\0';
            if (!cJSON_SetValuestring(text_item, orig)) {
                orig[cut] = saved;
                free(orig);
                return false;
            }
            orig[cut] = saved;

            if (serialize_check_fit(root, out, limit)) {
                best = cut;
                found = true;
                lo = mid + 1U;
            } else {
                if (mid == 0U) {
                    break;
                }
                hi = mid - 1U;
            }
        }

        if (found) {
            orig[best] = '\0';
            cJSON_SetValuestring(text_item, orig);
            bool ok = serialize_check_fit(root, out, limit);
            free(orig);
            return ok;
        }
        free(orig);
        return false;
    }

    /* Try trimming "results"[*]."reply" strings if present */
    cJSON *results = cJSON_GetObjectItemCaseSensitive(root, "results");
    if (results && cJSON_IsArray(results)) {
        int n = cJSON_GetArraySize(results);
        if (n <= 0) {
            return false;
        }
        char **origs = (char **)calloc((size_t)n, sizeof(char *));
        size_t *orig_lens = (size_t *)calloc((size_t)n, sizeof(size_t));
        if (!origs || !orig_lens) {
            free(origs);
            free(orig_lens);
            return false;
        }

        size_t max_reply = 0U;
        for (int i = 0; i < n; i++) {
            cJSON *el = cJSON_GetArrayItem(results, i);
            cJSON *rep = el ? cJSON_GetObjectItemCaseSensitive(el, "reply") : NULL;
            if (rep && cJSON_IsString(rep) && rep->valuestring) {
                size_t l = strlen(rep->valuestring);
                origs[i] = (char *)malloc(l + 1U);
                if (!origs[i]) {
                    for (int j = 0; j < i; j++) {
                        free(origs[j]);
                    }
                    free(origs);
                    free(orig_lens);
                    return false;
                }
                memcpy(origs[i], rep->valuestring, l + 1U);
                orig_lens[i] = l;
                if (l > max_reply) {
                    max_reply = l;
                }
            }
        }

        size_t lo = 0U;
        size_t hi = max_reply;
        size_t best = 0U;
        bool found = false;

        while (lo <= hi) {
            size_t mid = lo + (hi - lo) / 2U;
            for (int i = 0; i < n; i++) {
                if (!origs[i]) {
                    continue;
                }
                cJSON *el = cJSON_GetArrayItem(results, i);
                cJSON *rep = cJSON_GetObjectItemCaseSensitive(el, "reply");
                size_t cut = clamp_utf8_prefix(origs[i], mid);
                char saved = origs[i][cut];
                origs[i][cut] = '\0';
                cJSON_SetValuestring(rep, origs[i]);
                origs[i][cut] = saved;
            }

            if (serialize_check_fit(root, out, limit)) {
                best = mid;
                found = true;
                lo = mid + 1U;
            } else {
                if (mid == 0U) {
                    break;
                }
                hi = mid - 1U;
            }
        }

        bool ok = false;
        if (found) {
            for (int i = 0; i < n; i++) {
                if (!origs[i]) {
                    continue;
                }
                cJSON *el = cJSON_GetArrayItem(results, i);
                cJSON *rep = cJSON_GetObjectItemCaseSensitive(el, "reply");
                size_t cut = clamp_utf8_prefix(origs[i], best);
                origs[i][cut] = '\0';
                cJSON_SetValuestring(rep, origs[i]);
            }
            ok = serialize_check_fit(root, out, limit);
        }

        for (int i = 0; i < n; i++) {
            free(origs[i]);
        }
        free(origs);
        free(orig_lens);
        return ok;
    }

    return false;
}

#include "dks_proto_msg.h"

#include <stdio.h>
#include <string.h>

bool dks_json_check_depth_len(const char *json, size_t len, size_t max_depth)
{
    if (!json || max_depth == 0U) {
        return false;
    }

    size_t depth = 0U;
    bool in_string = false;
    bool escaped = false;

    for (size_t i = 0U; i < len; i++) {
        char c = json[i];
        if (c == '\0') {
            return false;
        }
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
        } else {
            if (c == '"') {
                in_string = true;
            } else if (c == '{' || c == '[') {
                depth++;
                if (depth > max_depth) {
                    return false;
                }
            } else if (c == '}' || c == ']') {
                if (depth > 0U) {
                    depth--;
                }
            }
        }
    }

    return true;
}

bool dks_json_check_depth(const char *json, size_t max_depth)
{
    if (!json) {
        return false;
    }
    return dks_json_check_depth_len(json, strlen(json), max_depth);
}

size_t dks_display_sanitize(const char *src, char *dst, size_t dst_cap)
{
    if (!dst || dst_cap == 0U) {
        return 0U;
    }
    if (!src) {
        dst[0] = '\0';
        return 0U;
    }
    size_t out_len = 0U;
    for (const unsigned char *p = (const unsigned char *)src;
         *p != '\0' && out_len + 1U < dst_cap;
         p++) {
        if (*p < 0x20U || *p == 0x7FU || (*p >= 0x80U && *p <= 0x9FU)) {
            continue;
        }
        dst[out_len++] = (char)*p;
    }
    dst[out_len] = '\0';
    return out_len;
}

bool dks_proto_parse_u32(const cJSON *item, uint32_t *out)
{
    if (!item || !cJSON_IsNumber(item)) {
        return false;
    }
    double d = item->valuedouble;
    /* Reject NaN, Inf, negatives, and >= 2^32 before casting to uint32_t */
    if (!(d >= 0.0 && d <= 4294967295.0)) {
        return false;
    }
    uint32_t v = (uint32_t)d;
    if ((double)v != d) {
        return false;
    }
    if (out) {
        *out = v;
    }
    return true;
}

bool dks_proto_parse_session_id(const cJSON *id_item, uint32_t *out_id)
{
    uint32_t v = 0;
    if (!dks_proto_parse_u32(id_item, &v) || v == 0U) {
        return false;
    }
    if (out_id) {
        *out_id = v;
    }
    return true;
}

bool dks_proto_build_auth_header(const char *device_id, char *out, size_t out_size)
{
    if (!device_id || device_id[0] == '\0' || !out || out_size == 0) {
        return false;
    }
    int n = snprintf(out, out_size, "Authorization: DKS-Bridge %s\r\n", device_id);
    if (n <= 0 || (size_t)n >= out_size) {
        out[0] = '\0';
        return false;
    }
    return true;
}

cJSON *dks_proto_build_hello(const dks_hello_params_t *p)
{
    if (!p) {
        return NULL;
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }

    if (!cJSON_AddStringToObject(root, "type", "hello") ||
        !cJSON_AddNumberToObject(root, "protocol", 1) ||
        !cJSON_AddStringToObject(root, "firmware", p->firmware ? p->firmware : "") ||
        !cJSON_AddStringToObject(root, "board", p->board ? p->board : "") ||
        !cJSON_AddStringToObject(root, "boardVariant", p->board_variant ? p->board_variant : "") ||
        !cJSON_AddStringToObject(root, "chipRev", p->chip_rev ? p->chip_rev : "") ||
        !cJSON_AddStringToObject(root, "keySource", p->key_source ? p->key_source : "") ||
        !cJSON_AddStringToObject(root, "link", p->link ? p->link : "ethernet") ||
        !cJSON_AddBoolToObject(root, "serialReady", p->serial_ready) ||
        !cJSON_AddNumberToObject(root, "serialBaud", (double)DKS_FIXED_SERIAL_BAUD) ||
        !cJSON_AddBoolToObject(root, "linked", p->linked) ||
        !cJSON_AddNumberToObject(root, "localUserGen", (double)p->local_user_gen)) {
        cJSON_Delete(root);
        return NULL;
    }

    if (!p->linked && p->claim_code_hash && p->claim_code_hash[0] != '\0') {
        if (!cJSON_AddStringToObject(root, "claimCodeHash", p->claim_code_hash)) {
            cJSON_Delete(root);
            return NULL;
        }
    }

    cJSON *features = cJSON_AddArrayToObject(root, "features");
    if (!features) {
        cJSON_Delete(root);
        return NULL;
    }

    if (p->wireless_enabled) {
        cJSON_AddItemToArray(features, cJSON_CreateString("wifi"));
        cJSON_AddItemToArray(features, cJSON_CreateString("ble"));
    }
    cJSON_AddItemToArray(features, cJSON_CreateString("serverHost"));
    if (p->local_auth_enabled) {
        cJSON_AddItemToArray(features, cJSON_CreateString("local_auth"));
    }
    if (p->console_auth_enabled) {
        cJSON_AddItemToArray(features, cJSON_CreateString("console_auth"));
    }
    if (p->ota_enabled) {
        cJSON_AddItemToArray(features, cJSON_CreateString("ota"));
    }
    if (p->key_source && strcmp(p->key_source, "ecdsa_efuse") == 0) {
        cJSON_AddItemToArray(features, cJSON_CreateString("hw_ecdsa"));
    }
    if (p->ext_led_gpio >= 0) {
        cJSON_AddItemToArray(features, cJSON_CreateString("identify_led"));
    }
    if (p->ext_btn_gpio >= 0) {
        cJSON_AddItemToArray(features, cJSON_CreateString("boot_button"));
    }

    return root;
}

cJSON *dks_proto_build_status(const dks_status_params_t *p)
{
    if (!p) {
        return NULL;
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }

    if (!cJSON_AddStringToObject(root, "type", "status") ||
        !cJSON_AddBoolToObject(root, "serialReady", p->serial_ready) ||
        !cJSON_AddStringToObject(root, "link", p->is_wifi ? "wifi" : "ethernet")) {
        cJSON_Delete(root);
        return NULL;
    }

    if (p->is_wifi) {
        if (!cJSON_AddNumberToObject(root, "wifiRssi", (double)p->wifi_rssi)) {
            cJSON_Delete(root);
            return NULL;
        }
    }

    if (!cJSON_AddNumberToObject(root, "uptimeS", (double)p->uptime_s) ||
        !cJSON_AddNumberToObject(root, "rxBytes", (double)p->rx_bytes) ||
        !cJSON_AddNumberToObject(root, "txBytes", (double)p->tx_bytes) ||
        !cJSON_AddNumberToObject(root, "dropped", (double)p->dropped) ||
        !cJSON_AddNumberToObject(root, "serialBaud", (double)DKS_FIXED_SERIAL_BAUD) ||
        !cJSON_AddStringToObject(root, "radio", p->radio ? p->radio : "ok") ||
        !cJSON_AddBoolToObject(root, "linked", p->linked) ||
        !cJSON_AddNumberToObject(root, "localUserGen", (double)p->local_user_gen)) {
        cJSON_Delete(root);
        return NULL;
    }

    return root;
}

cJSON *dks_proto_build_session_ack(uint32_t session_id, const char *state)
{
    if (!state) {
        return NULL;
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    if (!cJSON_AddStringToObject(root, "type", "session_ack") ||
        !cJSON_AddNumberToObject(root, "id", (double)session_id) ||
        !cJSON_AddStringToObject(root, "state", state)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

cJSON *dks_proto_build_credit(uint32_t session_id, uint32_t written)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    if (!cJSON_AddStringToObject(root, "type", "credit") ||
        !cJSON_AddNumberToObject(root, "id", (double)session_id) ||
        !cJSON_AddNumberToObject(root, "written", (double)written)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static bool serialize_cjson(cJSON *root, char *out, size_t cap)
{
    if (!root || !out || cap == 0U) {
        if (root) {
            cJSON_Delete(root);
        }
        return false;
    }
    char *printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!printed) {
        return false;
    }
    size_t len = strlen(printed);
    if (len >= cap) {
        cJSON_free(printed);
        out[0] = '\0';
        return false;
    }
    memcpy(out, printed, len + 1U);
    cJSON_free(printed);
    return true;
}

static bool copy_json_display_str(
    const cJSON *obj,
    const char *key,
    bool required,
    bool allow_empty,
    char *dst,
    size_t dst_cap)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!item || cJSON_IsNull(item)) {
        if (required) {
            return false;
        }
        if (dst_cap > 0U) {
            dst[0] = '\0';
        }
        return true;
    }
    if (!cJSON_IsString(item) || !item->valuestring || dst_cap == 0U) {
        return false;
    }
    size_t out_len = dks_display_sanitize(item->valuestring, dst, dst_cap);
    if (!allow_empty && out_len == 0U) {
        return false;
    }
    return true;
}

static bool copy_json_strict_str(
    const cJSON *obj,
    const char *key,
    bool required,
    bool allow_empty,
    char *dst,
    size_t dst_cap)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!item || cJSON_IsNull(item)) {
        if (required) {
            return false;
        }
        if (dst_cap > 0U) {
            dst[0] = '\0';
        }
        return true;
    }
    if (!cJSON_IsString(item) || !item->valuestring || dst_cap == 0U) {
        return false;
    }
    size_t len = strlen(item->valuestring);
    if (!allow_empty && len == 0U) {
        return false;
    }
    if (len >= dst_cap) {
        return false;
    }
    for (size_t i = 0U; i < len; i++) {
        unsigned char c = (unsigned char)item->valuestring[i];
        if (c < 0x20U || c == 0x7FU) {
            return false;
        }
    }
    memcpy(dst, item->valuestring, len + 1U);
    return true;
}

static cJSON *parse_dc24_object(const char *json, const char *expected_type, uint32_t *out_id)
{
    if (!json || !dks_json_check_depth(json, 16U)) {
        return NULL;
    }
    cJSON *root = cJSON_Parse(json);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
    if (!cJSON_IsString(type) || !type->valuestring ||
        strcmp(type->valuestring, expected_type) != 0) {
        cJSON_Delete(root);
        return NULL;
    }
    if (!dks_proto_parse_session_id(cJSON_GetObjectItemCaseSensitive(root, "id"), out_id)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

bool dks_proto_build_console_auth_start(uint32_t id, char *out, size_t cap)
{
    if (id == 0U || !out || cap == 0U) {
        return false;
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return false;
    }
    if (!cJSON_AddStringToObject(root, "type", "console_auth_start") ||
        !cJSON_AddNumberToObject(root, "id", (double)id)) {
        cJSON_Delete(root);
        return false;
    }
    return serialize_cjson(root, out, cap);
}

bool dks_proto_build_console_gate_assign(
    uint32_t id,
    const char *gate_phone,
    char *out,
    size_t cap)
{
    if (id == 0U || !gate_phone || gate_phone[0] == '\0' || !out || cap == 0U) {
        return false;
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return false;
    }
    if (!cJSON_AddStringToObject(root, "type", "console_gate_assign") ||
        !cJSON_AddNumberToObject(root, "id", (double)id) ||
        !cJSON_AddStringToObject(root, "gatePhone", gate_phone)) {
        cJSON_Delete(root);
        return false;
    }
    return serialize_cjson(root, out, cap);
}

bool dks_proto_parse_console_auth_challenge(
    const char *json,
    dks_console_auth_challenge_t *out)
{
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    uint32_t id = 0U;
    cJSON *root = parse_dc24_object(json, "console_auth_challenge", &id);
    if (!root) {
        return false;
    }
    out->id = id;

    if (!copy_json_display_str(root, "code", true, false, out->code, sizeof(out->code)) ||
        !copy_json_display_str(root, "url", true, false, out->url, sizeof(out->url)) ||
        !dks_proto_parse_u32(cJSON_GetObjectItemCaseSensitive(root, "expiresInS"),
                             &out->expires_in_s) ||
        out->expires_in_s == 0U) {
        cJSON_Delete(root);
        memset(out, 0, sizeof(*out));
        return false;
    }

    cJSON_Delete(root);
    return true;
}

bool dks_proto_parse_console_auth_result(
    const char *json,
    dks_console_auth_result_t *out)
{
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    uint32_t id = 0U;
    cJSON *root = parse_dc24_object(json, "console_auth_result", &id);
    if (!root) {
        return false;
    }
    out->id = id;

    if (!copy_json_strict_str(root, "status", true, false, out->status, sizeof(out->status))) {
        cJSON_Delete(root);
        memset(out, 0, sizeof(*out));
        return false;
    }
    if (strcmp(out->status, "approved") == 0) {
        out->ok = true;
    } else if (strcmp(out->status, "denied") == 0 || strcmp(out->status, "expired") == 0) {
        out->ok = false;
    } else {
        cJSON_Delete(root);
        memset(out, 0, sizeof(*out));
        return false;
    }

    if (!copy_json_display_str(root, "error", false, true, out->error, sizeof(out->error)) ||
        !copy_json_display_str(root, "user", false, true, out->username, sizeof(out->username))) {
        cJSON_Delete(root);
        memset(out, 0, sizeof(*out));
        return false;
    }

    const cJSON *gates = cJSON_GetObjectItemCaseSensitive(root, "gates");
    if (gates && !cJSON_IsNull(gates)) {
        if (!cJSON_IsArray(gates)) {
            cJSON_Delete(root);
            memset(out, 0, sizeof(*out));
            return false;
        }
        int arr_size = cJSON_GetArraySize(gates);
        if (arr_size > 0) {
            out->total_gates = (size_t)arr_size;
            if ((size_t)arr_size > DKS_MENU_MAX_GATES) {
                out->gates_truncated = true;
            }
        }
        const cJSON *g = NULL;
        cJSON_ArrayForEach(g, gates) {
            if (out->gate_count >= DKS_MENU_MAX_GATES) {
                break;
            }
            if (!cJSON_IsObject(g)) {
                cJSON_Delete(root);
                memset(out, 0, sizeof(*out));
                return false;
            }
            dks_menu_gate_t *dst = &out->gates[out->gate_count];
            if (!copy_json_display_str(g, "name", true, false, dst->name, sizeof(dst->name)) ||
                !copy_json_strict_str(g, "phone", true, false, dst->phone, sizeof(dst->phone))) {
                cJSON_Delete(root);
                memset(out, 0, sizeof(*out));
                return false;
            }
            const cJSON *assigned = cJSON_GetObjectItemCaseSensitive(g, "assigned");
            if (!cJSON_IsBool(assigned)) {
                cJSON_Delete(root);
                memset(out, 0, sizeof(*out));
                return false;
            }
            dst->is_current = cJSON_IsTrue(assigned);
            out->gate_count++;
        }
    }

    cJSON_Delete(root);
    return true;
}

bool dks_proto_parse_console_gate_assign_result(
    const char *json,
    dks_console_gate_assign_result_t *out)
{
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    uint32_t id = 0U;
    cJSON *root = parse_dc24_object(json, "console_gate_assign_result", &id);
    if (!root) {
        return false;
    }
    out->id = id;

    const cJSON *ok_item = cJSON_GetObjectItemCaseSensitive(root, "ok");
    if (!cJSON_IsBool(ok_item)) {
        cJSON_Delete(root);
        memset(out, 0, sizeof(*out));
        return false;
    }
    out->ok = cJSON_IsTrue(ok_item);

    if (!copy_json_display_str(root, "error", false, true, out->error, sizeof(out->error)) ||
        !copy_json_display_str(root, "gateName", false, true, out->gate_name, sizeof(out->gate_name)) ||
        !copy_json_strict_str(root, "gatePhone", false, true, out->gate_phone, sizeof(out->gate_phone))) {
        cJSON_Delete(root);
        memset(out, 0, sizeof(*out));
        return false;
    }

    cJSON_Delete(root);
    return true;
}

cJSON *dks_proto_build_ota_progress(
    const char *release_id,
    uint32_t bytes_written,
    uint32_t total_bytes,
    uint8_t percent)
{
    if (!release_id || release_id[0] == '\0') {
        return NULL;
    }
    if (percent > 100U) {
        percent = 100U;
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    if (!cJSON_AddStringToObject(root, "type", "ota_progress") ||
        !cJSON_AddStringToObject(root, "releaseId", release_id) ||
        !cJSON_AddNumberToObject(root, "bytesWritten", (double)bytes_written) ||
        !cJSON_AddNumberToObject(root, "totalBytes", (double)total_bytes) ||
        !cJSON_AddNumberToObject(root, "percent", (double)percent)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

cJSON *dks_proto_build_ota_result(
    const char *release_id,
    bool ok,
    const char *error,
    bool restarting)
{
    if (!release_id || release_id[0] == '\0') {
        return NULL;
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    if (!cJSON_AddStringToObject(root, "type", "ota_result") ||
        !cJSON_AddStringToObject(root, "releaseId", release_id) ||
        !cJSON_AddBoolToObject(root, "ok", ok)) {
        cJSON_Delete(root);
        return NULL;
    }
    if (!ok && error && error[0] != '\0') {
        if (!cJSON_AddStringToObject(root, "error", error)) {
            cJSON_Delete(root);
            return NULL;
        }
    }
    if (restarting) {
        if (!cJSON_AddBoolToObject(root, "restarting", true)) {
            cJSON_Delete(root);
            return NULL;
        }
    }
    return root;
}

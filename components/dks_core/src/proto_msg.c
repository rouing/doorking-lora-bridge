#include "dks_proto_msg.h"

#include <stdio.h>
#include <string.h>

bool dks_json_check_depth(const char *json, size_t max_depth)
{
    if (!json || max_depth == 0U) {
        return false;
    }

    size_t depth = 0U;
    bool in_string = false;
    bool escaped = false;

    for (const char *p = json; *p != '\0'; p++) {
        char c = *p;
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
    if (p->local_auth_enabled) {
        cJSON_AddItemToArray(features, cJSON_CreateString("local_auth"));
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

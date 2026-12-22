#include "dks_info_json.h"

#include <string.h>

cJSON *dks_info_build_json(const dks_info_params_t *p)
{
    if (!p) {
        return NULL;
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }

    if (!cJSON_AddBoolToObject(root, "ok", true) ||
        !cJSON_AddStringToObject(root, "deviceId", p->device_id ? p->device_id : "") ||
        !cJSON_AddStringToObject(root, "firmware", p->firmware ? p->firmware : "") ||
        !cJSON_AddStringToObject(root, "boardVariant", p->board_variant ? p->board_variant : "") ||
        !cJSON_AddStringToObject(root, "chipRev", p->chip_rev ? p->chip_rev : "") ||
        !cJSON_AddStringToObject(root, "keySource", p->key_source ? p->key_source : "") ||
        !cJSON_AddBoolToObject(root, "configured", p->configured) ||
        !cJSON_AddBoolToObject(root, "linked", p->linked) ||
        !cJSON_AddBoolToObject(root, "sec2Required", p->sec2_required) ||
        !cJSON_AddBoolToObject(root, "identifying", p->identifying)) {
        cJSON_Delete(root);
        return NULL;
    }

    if (p->ble_reason && p->ble_reason[0] != '\0') {
        if (!cJSON_AddStringToObject(root, "bleReason", p->ble_reason)) {
            cJSON_Delete(root);
            return NULL;
        }
    } else {
        if (!cJSON_AddNullToObject(root, "bleReason")) {
            cJSON_Delete(root);
            return NULL;
        }
    }

    if (!p->linked && p->claim_code && p->claim_code[0] != '\0') {
        if (!cJSON_AddStringToObject(root, "claimCode", p->claim_code)) {
            cJSON_Delete(root);
            return NULL;
        }
    }

    cJSON *features = cJSON_AddArrayToObject(root, "features");
    if (!features) {
        cJSON_Delete(root);
        return NULL;
    }
    if (!cJSON_AddItemToArray(features, cJSON_CreateString("local_setup_page")) ||
        !cJSON_AddItemToArray(features, cJSON_CreateString("serverHost"))) {
        cJSON_Delete(root);
        return NULL;
    }
    if (p->wireless_enabled) {
        if (!cJSON_AddItemToArray(features, cJSON_CreateString("wifi")) ||
            !cJSON_AddItemToArray(features, cJSON_CreateString("ble"))) {
            cJSON_Delete(root);
            return NULL;
        }
    }
    if (p->key_source && strcmp(p->key_source, "ecdsa_efuse") == 0) {
        if (!cJSON_AddItemToArray(features, cJSON_CreateString("hw_ecdsa"))) {
            cJSON_Delete(root);
            return NULL;
        }
    }
    if (p->ext_led_gpio >= 0) {
        if (!cJSON_AddItemToArray(features, cJSON_CreateString("identify_led"))) {
            cJSON_Delete(root);
            return NULL;
        }
    }
    if (p->ext_btn_gpio >= 0) {
        if (!cJSON_AddItemToArray(features, cJSON_CreateString("boot_button"))) {
            cJSON_Delete(root);
            return NULL;
        }
    }

    cJSON *network = cJSON_AddObjectToObject(root, "network");
    if (!network ||
        !cJSON_AddStringToObject(network, "link", p->net_link ? p->net_link : "none") ||
        !cJSON_AddStringToObject(network, "ipv4Mode", p->eth_use_static ? "static" : "dhcp") ||
        !cJSON_AddStringToObject(network, "hostname", p->hostname ? p->hostname : "")) {
        cJSON_Delete(root);
        return NULL;
    }

    cJSON *server = cJSON_AddObjectToObject(root, "server");
    if (!server ||
        !cJSON_AddStringToObject(server, "host", p->server_host ? p->server_host : "") ||
        !cJSON_AddStringToObject(server, "stage", p->server_stage ? p->server_stage : "no_network") ||
        !cJSON_AddStringToObject(server, "state", p->server_state ? p->server_state : "unknown")) {
        cJSON_Delete(root);
        return NULL;
    }

    if (!cJSON_AddBoolToObject(root, "serialReady", p->serial_ready)) {
        cJSON_Delete(root);
        return NULL;
    }

    return root;
}

bool dks_info_format_json(const dks_info_params_t *p, char *out, size_t out_size)
{
    if (!p || !out || out_size == 0) {
        return false;
    }
    cJSON *root = dks_info_build_json(p);
    if (!root) {
        return false;
    }
    char *printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!printed) {
        return false;
    }
    size_t len = strlen(printed);
    if (len + 1 > out_size) {
        cJSON_free(printed);
        return false;
    }
    memcpy(out, printed, len + 1);
    cJSON_free(printed);
    return true;
}

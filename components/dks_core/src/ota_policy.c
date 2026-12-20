#include "dks_ota_policy.h"

#include <stdio.h>
#include <string.h>

#include "dks_url_host.h"

const char *dks_ota_err_code(dks_ota_err_t err)
{
    switch (err) {
    case DKS_OTA_ERR_INVALID_FIELD:
        return "invalid_field";
    case DKS_OTA_ERR_VARIANT_MISMATCH:
        return "ota_variant_mismatch";
    case DKS_OTA_ERR_INVALID_RELEASE:
        return "ota_invalid_release";
    case DKS_OTA_ERR_REDIRECT_REFUSED:
        return "ota_redirect_refused";
    case DKS_OTA_ERR_DOWNLOAD_FAILED:
        return "ota_download_failed";
    case DKS_OTA_ERR_SHA256_MISMATCH:
        return "ota_sha256_mismatch";
    case DKS_OTA_ERR_VERIFY_FAILED:
        return "ota_verify_failed";
    case DKS_OTA_ERR_IN_PROGRESS:
        return "ota_in_progress";
    case DKS_OTA_ERR_ROLLBACK_PENDING:
        return "ota_rollback_pending";
    case DKS_OTA_ERR_NOT_ACTIVE:
        return "ota_not_active";
    case DKS_OTA_ERR_SESSION_OPEN:
        return "session_open";
    case DKS_OTA_ERR_BUSY:
        return "busy";
    case DKS_OTA_ERR_INVALID_SIZE:
        return "invalid_size";
    case DKS_OTA_ERR_TRANSPORT_MISMATCH:
        return "transport_mismatch";
    case DKS_OTA_ERR_OFFSET_MISMATCH:
        return "offset_mismatch";
    case DKS_OTA_ERR_INCOMPLETE:
        return "incomplete";
    case DKS_OTA_OK:
    case DKS_OTA_ERR_NEED_MORE:
    default:
        return NULL;
    }
}

bool dks_ota_is_valid_variant(const char *variant)
{
    if (!variant) {
        return false;
    }
    return strcmp(variant, "p4-eth") == 0 ||
           strcmp(variant, "p4-wifi6") == 0 ||
           strcmp(variant, "p4-nano") == 0;
}

dks_ota_err_t dks_ota_validate_variant(const char *req_variant, const char *compiled_variant)
{
    if (!dks_ota_is_valid_variant(req_variant)) {
        return DKS_OTA_ERR_INVALID_FIELD;
    }
    if (!compiled_variant || strcmp(req_variant, compiled_variant) != 0) {
        return DKS_OTA_ERR_VARIANT_MISMATCH;
    }
    return DKS_OTA_OK;
}

bool dks_ota_is_valid_release_id(const char *release_id)
{
    if (!release_id || release_id[0] == '\0') {
        return false;
    }
    size_t len = strlen(release_id);
    if (len < 1U || len >= DKS_OTA_RELEASE_ID_MAX) {
        return false;
    }
    for (size_t i = 0U; i < len; i++) {
        unsigned char c = (unsigned char)release_id[i];
        bool ok = (c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') ||
                  c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

dks_ota_err_t dks_ota_build_url(
    const char *server_url,
    const char *release_id,
    char *out,
    size_t out_cap)
{
    if (!dks_ota_is_valid_release_id(release_id)) {
        return DKS_OTA_ERR_INVALID_RELEASE;
    }
    if (!out || out_cap == 0U) {
        return DKS_OTA_ERR_INVALID_FIELD;
    }
    out[0] = '\0';

    dks_wss_url_t parsed;
    if (!dks_url_parse_wss(server_url, &parsed)) {
        return DKS_OTA_ERR_INVALID_FIELD;
    }

    int n = 0;
    if (parsed.has_port) {
        n = snprintf(out, out_cap, "https://%s:%u/api/bridge/v1/ota/%s",
                     parsed.host, (unsigned)parsed.port, release_id);
    } else {
        n = snprintf(out, out_cap, "https://%s/api/bridge/v1/ota/%s",
                     parsed.host, release_id);
    }
    if (n <= 0 || (size_t)n >= out_cap) {
        out[0] = '\0';
        return DKS_OTA_ERR_INVALID_FIELD;
    }
    return DKS_OTA_OK;
}

dks_ota_err_t dks_ota_check_app_desc(
    const uint8_t *buf,
    size_t len,
    const char *running_project_name)
{
    if (!buf || len < DKS_OTA_APP_DESC_MIN_LEN) {
        return DKS_OTA_ERR_NEED_MORE;
    }

    uint32_t magic = (uint32_t)buf[DKS_OTA_APP_DESC_OFFSET] |
                     ((uint32_t)buf[DKS_OTA_APP_DESC_OFFSET + 1U] << 8U) |
                     ((uint32_t)buf[DKS_OTA_APP_DESC_OFFSET + 2U] << 16U) |
                     ((uint32_t)buf[DKS_OTA_APP_DESC_OFFSET + 3U] << 24U);
    if (magic != DKS_OTA_APP_DESC_MAGIC) {
        return DKS_OTA_ERR_VERIFY_FAILED;
    }

    const char *proj = (const char *)(buf + DKS_OTA_PROJECT_NAME_OFFSET);
    size_t proj_len = strnlen(proj, DKS_OTA_PROJECT_NAME_LEN);
    if (proj_len == DKS_OTA_PROJECT_NAME_LEN) {
        return DKS_OTA_ERR_VARIANT_MISMATCH;
    }

    if (!running_project_name || strcmp(proj, running_project_name) != 0) {
        return DKS_OTA_ERR_VARIANT_MISMATCH;
    }

    return DKS_OTA_OK;
}

bool dks_ota_is_valid_sha256_hex(const char *sha256)
{
    if (!sha256) {
        return false;
    }
    if (strlen(sha256) != DKS_OTA_SHA256_HEX_LEN) {
        return false;
    }
    for (size_t i = 0U; i < DKS_OTA_SHA256_HEX_LEN; i++) {
        unsigned char c = (unsigned char)sha256[i];
        bool ok = (c >= '0' && c <= '9') ||
                  (c >= 'a' && c <= 'f') ||
                  (c >= 'A' && c <= 'F');
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool dks_ota_is_valid_size(uint32_t size, uint32_t max_partition_size)
{
    return size >= DKS_OTA_APP_DESC_MIN_LEN && size <= max_partition_size;
}

dks_ota_err_t dks_ota_map_http_status(int http_status)
{
    if (http_status == 200) {
        return DKS_OTA_OK;
    }
    if (http_status >= 300 && http_status <= 399) {
        return DKS_OTA_ERR_REDIRECT_REFUSED;
    }
    return DKS_OTA_ERR_DOWNLOAD_FAILED;
}

dks_ota_err_t dks_ota_check_start_guards(const dks_ota_guard_state_t *st)
{
    if (!st) {
        return DKS_OTA_ERR_BUSY;
    }
    if (st->ota_in_progress) {
        return DKS_OTA_ERR_IN_PROGRESS;
    }
    if (st->rollback_pending) {
        return DKS_OTA_ERR_ROLLBACK_PENDING;
    }
    if (st->session_active) {
        return DKS_OTA_ERR_SESSION_OPEN;
    }
    if (st->rct_active || st->stick_update_active) {
        return DKS_OTA_ERR_BUSY;
    }
    return DKS_OTA_OK;
}

dks_ota_local_transport_t dks_ota_local_transport_for_carrier(bool carrier_is_ble)
{
    return carrier_is_ble ? DKS_OTA_LOCAL_TRANSPORT_BLE : DKS_OTA_LOCAL_TRANSPORT_LAN;
}

bool dks_ota_ble_write_allowed(bool linked, bool sec2_authenticated)
{
    return !linked || sec2_authenticated;
}

dks_ota_err_t dks_ota_can_start_local(
    bool cloud_active,
    bool local_active,
    bool rollback_pending,
    size_t total_size,
    size_t part_size)
{
    if (rollback_pending) {
        return DKS_OTA_ERR_ROLLBACK_PENDING;
    }
    if (cloud_active || local_active) {
        return DKS_OTA_ERR_IN_PROGRESS;
    }
    if (total_size < DKS_OTA_APP_DESC_MIN_LEN || total_size > part_size) {
        return DKS_OTA_ERR_INVALID_SIZE;
    }
    return DKS_OTA_OK;
}

dks_ota_err_t dks_ota_check_local_write(
    bool active,
    dks_ota_local_transport_t active_transport,
    dks_ota_local_transport_t caller_transport,
    size_t offset,
    size_t written,
    size_t chunk_len,
    size_t total)
{
    if (!active) {
        return DKS_OTA_ERR_NOT_ACTIVE;
    }
    if (active_transport != caller_transport) {
        return DKS_OTA_ERR_TRANSPORT_MISMATCH;
    }
    if (offset != written) {
        return DKS_OTA_ERR_OFFSET_MISMATCH;
    }
    if (chunk_len == 0U || written > total || chunk_len > total - written) {
        return DKS_OTA_ERR_INVALID_SIZE;
    }
    return DKS_OTA_OK;
}

dks_ota_err_t dks_ota_check_local_finish(
    bool active,
    dks_ota_local_transport_t active_transport,
    dks_ota_local_transport_t caller_transport,
    bool ota_begun,
    size_t written,
    size_t total)
{
    if (!active) {
        return DKS_OTA_ERR_NOT_ACTIVE;
    }
    if (active_transport != caller_transport) {
        return DKS_OTA_ERR_TRANSPORT_MISMATCH;
    }
    if (!ota_begun || written != total) {
        return DKS_OTA_ERR_INCOMPLETE;
    }
    return DKS_OTA_OK;
}

void dks_ota_progress_init(dks_ota_progress_throttle_t *t)
{
    if (!t) {
        return;
    }
    t->has_sent = false;
    t->last_percent = 0U;
    t->last_sent_ms = 0ULL;
}

uint8_t dks_ota_calc_percent(uint32_t bytes_written, uint32_t total_bytes)
{
    if (total_bytes == 0U) {
        return 0U;
    }
    uint64_t pct = ((uint64_t)bytes_written * 100ULL) / (uint64_t)total_bytes;
    if (pct > 100ULL) {
        pct = 100ULL;
    }
    return (uint8_t)pct;
}

bool dks_ota_progress_should_send(
    dks_ota_progress_throttle_t *t,
    uint32_t bytes_written,
    uint32_t total_bytes,
    uint64_t now_ms,
    uint8_t *out_percent)
{
    uint8_t pct = dks_ota_calc_percent(bytes_written, total_bytes);
    if (out_percent) {
        *out_percent = pct;
    }
    if (!t) {
        return false;
    }

    bool send = false;
    if (!t->has_sent) {
        send = true;
    } else if (pct == 100U && t->last_percent < 100U) {
        send = true;
    } else if (pct >= (uint8_t)(t->last_percent + DKS_OTA_PROGRESS_MIN_PCT)) {
        send = true;
    } else if (now_ms >= t->last_sent_ms &&
               (now_ms - t->last_sent_ms) >= DKS_OTA_PROGRESS_MIN_MS &&
               pct < 100U) {
        send = true;
    }

    if (send) {
        t->has_sent = true;
        t->last_percent = pct;
        t->last_sent_ms = now_ms;
    }
    return send;
}

dks_ota_err_t dks_ota_check_abort(
    bool ota_active,
    const char *active_release_id,
    const char *req_release_id)
{
    if (!ota_active) {
        return DKS_OTA_ERR_NOT_ACTIVE;
    }
    if (req_release_id && req_release_id[0] != '\0') {
        if (!dks_ota_is_valid_release_id(req_release_id)) {
            return DKS_OTA_ERR_INVALID_RELEASE;
        }
        if (!active_release_id || strcmp(active_release_id, req_release_id) != 0) {
            return DKS_OTA_ERR_NOT_ACTIVE;
        }
    }
    return DKS_OTA_OK;
}

static bool is_printable_ascii_range(const char *s, size_t min_len, size_t max_len)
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

static bool is_valid_b64_str(const char *s, size_t min_len, size_t max_len)
{
    if (!s) {
        return false;
    }
    size_t len = strlen(s);
    if (len < min_len || len > max_len || (len % 4U) != 0U) {
        return false;
    }
    size_t pad = 0U;
    for (size_t i = 0U; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '=') {
            pad++;
            if (i < len - 2U) {
                return false;
            }
        } else {
            if (pad > 0U) {
                return false;
            }
            bool ok = (c >= 'A' && c <= 'Z') ||
                      (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') ||
                      c == '+' || c == '/';
            if (!ok) {
                return false;
            }
        }
    }
    return pad <= 2U;
}

bool dks_ota_validate_pq_sig(
    const cJSON *pq_sig,
    char *alg_out,
    size_t alg_cap,
    char *key_id_out,
    size_t key_id_cap,
    char *sig_b64_out,
    size_t sig_b64_cap)
{
    if (!pq_sig) {
        return true;
    }
    if (!cJSON_IsObject(pq_sig)) {
        return false;
    }

    const cJSON *alg = cJSON_GetObjectItemCaseSensitive(pq_sig, "alg");
    const cJSON *key_id = cJSON_GetObjectItemCaseSensitive(pq_sig, "keyId");
    const cJSON *sig_b64 = cJSON_GetObjectItemCaseSensitive(pq_sig, "sigB64");

    if (!alg || !cJSON_IsString(alg) || !alg->valuestring ||
        !is_printable_ascii_range(alg->valuestring, 1U, DKS_OTA_PQ_ALG_MAX - 1U)) {
        return false;
    }
    if (!key_id || !cJSON_IsString(key_id) || !key_id->valuestring ||
        !is_printable_ascii_range(key_id->valuestring, 1U, DKS_OTA_PQ_KEY_ID_MAX - 1U)) {
        return false;
    }
    if (!sig_b64 || !cJSON_IsString(sig_b64) || !sig_b64->valuestring ||
        !is_valid_b64_str(sig_b64->valuestring, 4U, DKS_OTA_PQ_SIG_B64_MAX - 1U)) {
        return false;
    }

    if (alg_out && alg_cap > 0U) {
        snprintf(alg_out, alg_cap, "%s", alg->valuestring);
    }
    if (key_id_out && key_id_cap > 0U) {
        snprintf(key_id_out, key_id_cap, "%s", key_id->valuestring);
    }
    if (sig_b64_out && sig_b64_cap > 0U) {
        snprintf(sig_b64_out, sig_b64_cap, "%s", sig_b64->valuestring);
    }
    return true;
}

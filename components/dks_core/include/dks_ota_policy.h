#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "dks_carrier_fields.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_OTA_RELEASE_ID_MAX 65U
#define DKS_OTA_VERSION_MAX 64U
#define DKS_OTA_BOARD_VARIANT_MAX 16U
#define DKS_OTA_SHA256_HEX_LEN 64U
#define DKS_OTA_TOKEN_MAX 256U
#define DKS_OTA_URL_MAX 256U
#define DKS_OTA_PQ_ALG_MAX 32U
#define DKS_OTA_PQ_KEY_ID_MAX 64U
#define DKS_OTA_PQ_SIG_B64_MAX 512U

#define DKS_OTA_MAX_PARTITION_SIZE (4U * 1024U * 1024U)
#define DKS_OTA_PROGRESS_MIN_PCT 10U
#define DKS_OTA_PROGRESS_MIN_MS 2000ULL

#define DKS_OTA_APP_DESC_MIN_LEN 288U
#define DKS_OTA_APP_DESC_OFFSET 32U
#define DKS_OTA_APP_DESC_MAGIC 0xABCD5432UL
#define DKS_OTA_PROJECT_NAME_OFFSET (DKS_OTA_APP_DESC_OFFSET + 48U)
#define DKS_OTA_PROJECT_NAME_LEN 32U

typedef enum {
    DKS_OTA_OK = 0,
    DKS_OTA_ERR_INVALID_FIELD,
    DKS_OTA_ERR_VARIANT_MISMATCH,
    DKS_OTA_ERR_INVALID_RELEASE,
    DKS_OTA_ERR_REDIRECT_REFUSED,
    DKS_OTA_ERR_DOWNLOAD_FAILED,
    DKS_OTA_ERR_SHA256_MISMATCH,
    DKS_OTA_ERR_VERIFY_FAILED,
    DKS_OTA_ERR_IN_PROGRESS,
    DKS_OTA_ERR_ROLLBACK_PENDING,
    DKS_OTA_ERR_NOT_ACTIVE,
    DKS_OTA_ERR_SESSION_OPEN,
    DKS_OTA_ERR_BUSY,
    DKS_OTA_ERR_NEED_MORE,
    DKS_OTA_ERR_INVALID_SIZE,
    DKS_OTA_ERR_TRANSPORT_MISMATCH,
    DKS_OTA_ERR_OFFSET_MISMATCH,
    DKS_OTA_ERR_INCOMPLETE,
} dks_ota_err_t;

typedef enum {
    DKS_OTA_LOCAL_TRANSPORT_LAN = 0,
    DKS_OTA_LOCAL_TRANSPORT_BLE = 1,
} dks_ota_local_transport_t;

typedef struct {
    bool session_active;
    bool rct_active;
    bool stick_update_active;
    bool ota_in_progress;
    bool rollback_pending;
} dks_ota_guard_state_t;

typedef struct {
    bool has_sent;
    uint8_t last_percent;
    uint64_t last_sent_ms;
} dks_ota_progress_throttle_t;

/* Map dks_ota_err_t to RC-13 wire error code string, or NULL for OK / NEED_MORE. */
const char *dks_ota_err_code(dks_ota_err_t err);

/* True iff variant is "p4-eth", "p4-wifi6", or "p4-nano". */
bool dks_ota_is_valid_variant(const char *variant);

/*
 * Validate boardVariant (RC-24 / RC-26):
 *   - missing / empty / not ("p4-eth" | "p4-wifi6" | "p4-nano") -> DKS_OTA_ERR_INVALID_FIELD
 *   - valid value != compiled_variant                            -> DKS_OTA_ERR_VARIANT_MISMATCH
 *   - matches compiled_variant                                   -> DKS_OTA_OK
 */
dks_ota_err_t dks_ota_validate_variant(const char *req_variant, const char *compiled_variant);

/* True iff release_id matches ^[A-Za-z0-9_-]{1,64}$. */
bool dks_ota_is_valid_release_id(const char *release_id);

/*
 * Build "https://<host[:port]>/api/bridge/v1/ota/<releaseId>" from server_host.
 * Strictly requires valid serverHost and releaseId.
 */
dks_ota_err_t dks_ota_build_url(const char *server_host, const char *release_id, char *out, size_t out_cap);

/*
 * Verify ESP-IDF image header + esp_app_desc_t project_name (G-4 / C-13):
 *   - len < 288 -> DKS_OTA_ERR_NEED_MORE
 *   - magic_word at offset 32 != 0xABCD5432 -> DKS_OTA_ERR_VERIFY_FAILED
 *   - project_name at offset 80 (32 bytes) not NUL-terminated or != running_project_name
 *       -> DKS_OTA_ERR_VARIANT_MISMATCH
 */
dks_ota_err_t dks_ota_check_app_desc(const uint8_t *buf, size_t len, const char *running_project_name);

/* True iff sha256 is exactly 64 hex characters (0-9, a-f, A-F). */
bool dks_ota_is_valid_sha256_hex(const char *sha256);

/* True iff DKS_OTA_APP_DESC_MIN_LEN <= size <= max_partition_size. */
bool dks_ota_is_valid_size(uint32_t size, uint32_t max_partition_size);

/* Map HTTP status code: 200 -> OK, 300..399 -> REDIRECT_REFUSED, else -> DOWNLOAD_FAILED. */
dks_ota_err_t dks_ota_map_http_status(int http_status);

/* Check active session / RCT / stick update / ota_in_progress / rollback_pending guards. */
dks_ota_err_t dks_ota_check_start_guards(const dks_ota_guard_state_t *st);

/* Map provisioning carrier to local OTA transport. Returns false for UART, unknown carriers, or out == NULL. */
bool dks_ota_local_transport_for_carrier(dks_prov_carrier_t carrier, dks_ota_local_transport_t *out);

/* True iff a BLE OTA characteristic write is authorized. */
bool dks_ota_ble_write_allowed(bool linked, bool sec2_authenticated);

/* Check local streaming OTA begin guards (mutual exclusion, rollback, image size). */
dks_ota_err_t dks_ota_can_start_local(bool cloud_active, bool local_active, bool rollback_pending, size_t total_size,
                                      size_t part_size);

/* Check local streaming OTA write guards (active, transport ownership, offset, overflow). */
dks_ota_err_t dks_ota_check_local_write(bool active, dks_ota_local_transport_t active_transport,
                                        dks_ota_local_transport_t caller_transport, size_t offset, size_t written,
                                        size_t chunk_len, size_t total);

/* Check local streaming OTA finish guards (active, transport ownership, completion). */
dks_ota_err_t dks_ota_check_local_finish(bool active, dks_ota_local_transport_t active_transport,
                                         dks_ota_local_transport_t caller_transport, bool ota_begun, size_t written,
                                         size_t total);

/* Progress calculation & throttling (DC-25: >=10 pct pts or >=2000ms, plus final 100%). */
void dks_ota_progress_init(dks_ota_progress_throttle_t *t);
uint8_t dks_ota_calc_percent(uint32_t bytes_written, uint32_t total_bytes);
bool dks_ota_progress_should_send(dks_ota_progress_throttle_t *t, uint32_t bytes_written, uint32_t total_bytes,
                                  uint64_t now_ms, uint8_t *out_percent);

/* Validate ota_abort against active state and optional req_release_id. */
dks_ota_err_t dks_ota_check_abort(bool ota_active, const char *active_release_id, const char *req_release_id);

/*
 * Validate optional reserved pqSig JSON object ({alg, keyId, sigB64}).
 * Returns true if pq_sig is NULL (absent) or a valid object with non-empty
 * alg, keyId, and base64 sigB64. Optional output buffers may be NULL.
 */
bool dks_ota_validate_pq_sig(const cJSON *pq_sig, char *alg_out, size_t alg_cap, char *key_id_out, size_t key_id_cap,
                             char *sig_b64_out, size_t sig_b64_cap);

#ifdef __cplusplus
}
#endif

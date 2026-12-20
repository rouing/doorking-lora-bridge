#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "dks_ota_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char state[16]; /* "idle" | "downloading" | "verifying" | "rebooting" */
    bool has_release;
    char release_id[DKS_OTA_RELEASE_ID_MAX];
    char version[DKS_OTA_VERSION_MAX];
    uint8_t percent;
    uint32_t bytes_written;
    uint32_t total_bytes;
    bool has_last_result;
    bool last_ok;
    char last_release_id[DKS_OTA_RELEASE_ID_MAX];
    char last_error[32];
} ota_status_t;

void ota_mgr_init(void);
bool ota_mgr_is_active(void);
bool ota_mgr_is_rollback_pending(void);

dks_ota_err_t ota_mgr_start(
    const char *release_id,
    const char *version,
    const char *board_variant,
    const char *sha256_hex,
    uint32_t expected_size,
    const char *ota_token,
    const char **invalid_field_out);

void ota_mgr_get_status(ota_status_t *out);
dks_ota_err_t ota_mgr_abort(const char *release_id);

/* Local streaming OTA (BLE GATT / LAN HTTP). Mutually exclusive with cloud OTA. */
typedef enum {
    OTA_LOCAL_TRANSPORT_LAN = DKS_OTA_LOCAL_TRANSPORT_LAN,
    OTA_LOCAL_TRANSPORT_BLE = DKS_OTA_LOCAL_TRANSPORT_BLE,
} ota_local_transport_t;

#define OTA_MGR_LOCAL_TOKEN_HEX_LEN 32U
esp_err_t ota_mgr_local_begin(ota_local_transport_t transport,
                              const char *board_variant, size_t total_size, const char *sha256_hex,
                              char *upload_token_out, size_t token_cap, char *err_out, size_t err_cap);
esp_err_t ota_mgr_local_write(ota_local_transport_t transport,
                              size_t offset, const uint8_t *data, size_t len,
                              size_t *expected_offset_out, char *err_out, size_t err_cap);
esp_err_t ota_mgr_local_finish(ota_local_transport_t transport, char *err_out, size_t err_cap);
void ota_mgr_local_abort(ota_local_transport_t transport);
bool ota_mgr_local_verify_token(const char *token);
bool ota_mgr_local_is_active(void);

void ota_mgr_cancel_rollback_timer(void);
void ota_mgr_tick_rollback(void);

#ifdef __cplusplus
}
#endif

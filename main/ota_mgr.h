#pragma once

#include <stdbool.h>
#include <stdint.h>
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

void ota_mgr_cancel_rollback_timer(void);
void ota_mgr_tick_rollback(void);

#ifdef __cplusplus
}
#endif

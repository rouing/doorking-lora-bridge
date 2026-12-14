#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DKS_NVS_KEY_ERR_OK = 0,
    DKS_NVS_KEY_ERR_NOT_INITIALIZED,
    DKS_NVS_KEY_ERR_CORRUPT_KEY_PART,
    DKS_NVS_KEY_ERR_PART_MISSING,
    DKS_NVS_KEY_ERR_OTHER,
} dks_nvs_key_err_t;

typedef enum {
    DKS_NVS_KEY_ACT_PROCEED = 0,
    DKS_NVS_KEY_ACT_ERASE_NVS_AND_GENERATE_KEYS,
    DKS_NVS_KEY_ACT_RESTART,
} dks_nvs_key_action_t;

typedef enum {
    DKS_NVS_MOUNT_ERR_OK = 0,
    DKS_NVS_MOUNT_ERR_NO_FREE_PAGES,
    DKS_NVS_MOUNT_ERR_NEW_VERSION_FOUND,
    DKS_NVS_MOUNT_ERR_OTHER,
} dks_nvs_mount_err_t;

typedef enum {
    DKS_NVS_MOUNT_ACT_OK = 0,
    DKS_NVS_MOUNT_ACT_ERASE_NVS_AND_RETRY,
    DKS_NVS_MOUNT_ACT_RESTART,
} dks_nvs_mount_action_t;

/* Decide recovery action for nvs_flash_read_security_cfg() on locked production units. */
dks_nvs_key_action_t dks_nvs_policy_on_key_read(dks_nvs_key_err_t err);

/*
 * Decide recovery action for mounting the "nvs" partition on attempt 0 (initial) or 1 (retry).
 * Applies identically to unlocked bench and locked production units: never erases "nvs_keys";
 * on recoverable errors (attempt 0) erases only "nvs" and retries once.
 */
dks_nvs_mount_action_t dks_nvs_policy_on_mount(dks_nvs_mount_err_t err,
                                               uint8_t attempt);

#ifdef __cplusplus
}
#endif

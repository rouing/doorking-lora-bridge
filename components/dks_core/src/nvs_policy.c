#include "dks_nvs_policy.h"

dks_nvs_key_action_t dks_nvs_policy_on_key_read(dks_nvs_key_err_t err)
{
    switch (err) {
    case DKS_NVS_KEY_ERR_OK:
        return DKS_NVS_KEY_ACT_PROCEED;
    case DKS_NVS_KEY_ERR_NOT_INITIALIZED:
    case DKS_NVS_KEY_ERR_CORRUPT_KEY_PART:
        /* Regenerating keys always implies erasing "nvs" first so no stale plaintext remains. */
        return DKS_NVS_KEY_ACT_ERASE_NVS_AND_GENERATE_KEYS;
    case DKS_NVS_KEY_ERR_PART_MISSING:
    case DKS_NVS_KEY_ERR_OTHER:
    default:
        return DKS_NVS_KEY_ACT_RESTART;
    }
}

dks_nvs_mount_action_t dks_nvs_policy_on_mount(dks_nvs_mount_err_t err,
                                               uint8_t attempt)
{
    if (err == DKS_NVS_MOUNT_ERR_OK) {
        return DKS_NVS_MOUNT_ACT_OK;
    }

    if ((err == DKS_NVS_MOUNT_ERR_NO_FREE_PAGES ||
         err == DKS_NVS_MOUNT_ERR_NEW_VERSION_FOUND) &&
        attempt == 0U) {
        return DKS_NVS_MOUNT_ACT_ERASE_NVS_AND_RETRY;
    }

    return DKS_NVS_MOUNT_ACT_RESTART;
}

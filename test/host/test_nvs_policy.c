#include "dks_nvs_policy.h"
#include "unity.h"

static void test_nvs_key_read_policy(void)
{
    TEST_ASSERT_EQUAL_INT(DKS_NVS_KEY_ACT_PROCEED,
                          dks_nvs_policy_on_key_read(DKS_NVS_KEY_ERR_OK));
    TEST_ASSERT_EQUAL_INT(DKS_NVS_KEY_ACT_ERASE_NVS_AND_GENERATE_KEYS,
                          dks_nvs_policy_on_key_read(DKS_NVS_KEY_ERR_NOT_INITIALIZED));
    TEST_ASSERT_EQUAL_INT(DKS_NVS_KEY_ACT_ERASE_NVS_AND_GENERATE_KEYS,
                          dks_nvs_policy_on_key_read(DKS_NVS_KEY_ERR_CORRUPT_KEY_PART));
    TEST_ASSERT_EQUAL_INT(DKS_NVS_KEY_ACT_RESTART,
                          dks_nvs_policy_on_key_read(DKS_NVS_KEY_ERR_PART_MISSING));
    TEST_ASSERT_EQUAL_INT(DKS_NVS_KEY_ACT_RESTART,
                          dks_nvs_policy_on_key_read(DKS_NVS_KEY_ERR_OTHER));
}

static void test_nvs_mount_policy(void)
{
    TEST_ASSERT_EQUAL_INT(DKS_NVS_MOUNT_ACT_OK,
                          dks_nvs_policy_on_mount(DKS_NVS_MOUNT_ERR_OK, 0));
    TEST_ASSERT_EQUAL_INT(DKS_NVS_MOUNT_ACT_OK,
                          dks_nvs_policy_on_mount(DKS_NVS_MOUNT_ERR_OK, 1));

    /* First attempt: recoverable errors erase ONLY "nvs" and retry once */
    TEST_ASSERT_EQUAL_INT(DKS_NVS_MOUNT_ACT_ERASE_NVS_AND_RETRY,
                          dks_nvs_policy_on_mount(DKS_NVS_MOUNT_ERR_NO_FREE_PAGES, 0));
    TEST_ASSERT_EQUAL_INT(DKS_NVS_MOUNT_ACT_ERASE_NVS_AND_RETRY,
                          dks_nvs_policy_on_mount(DKS_NVS_MOUNT_ERR_NEW_VERSION_FOUND, 0));

    /* Second attempt: any failure restarts */
    TEST_ASSERT_EQUAL_INT(DKS_NVS_MOUNT_ACT_RESTART,
                          dks_nvs_policy_on_mount(DKS_NVS_MOUNT_ERR_NO_FREE_PAGES, 1));
    TEST_ASSERT_EQUAL_INT(DKS_NVS_MOUNT_ACT_RESTART,
                          dks_nvs_policy_on_mount(DKS_NVS_MOUNT_ERR_NEW_VERSION_FOUND, 1));

    /* Unrecoverable errors restart immediately */
    TEST_ASSERT_EQUAL_INT(DKS_NVS_MOUNT_ACT_RESTART,
                          dks_nvs_policy_on_mount(DKS_NVS_MOUNT_ERR_OTHER, 0));
}

void register_nvs_policy_tests(void)
{
    RUN_TEST(test_nvs_key_read_policy);
    RUN_TEST(test_nvs_mount_policy);
}

#include "unity.h"

void register_trigger_scan_tests(void);
void register_url_host_tests(void);
void register_backoff_tests(void);
void register_cfg_validate_tests(void);
void register_nvs_policy_tests(void);

void setUp(void) {}
void tearDown(void) {}

int main(void)
{
    UNITY_BEGIN();
    register_trigger_scan_tests();
    register_url_host_tests();
    register_backoff_tests();
    register_cfg_validate_tests();
    register_nvs_policy_tests();
    return UNITY_END();
}

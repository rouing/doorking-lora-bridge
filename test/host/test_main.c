#include "unity.h"

void register_trigger_scan_tests(void);
void register_url_host_tests(void);
void register_backoff_tests(void);
void register_cfg_validate_tests(void);
void register_nvs_policy_tests(void);
void register_proto_msg_tests(void);
void register_conn_guard_tests(void);
void register_credit_pacer_tests(void);
void register_text_pacer_tests(void);
void register_close_drain_tests(void);
void register_claim_code_tests(void);
void register_http_check_tests(void);
void register_backoff_persist_tests(void);
void register_restart_policy_tests(void);
void register_carrier_fields_tests(void);
void register_info_json_tests(void);
void register_session_seq_tests(void);
void register_at_grammar_tests(void);
void register_at_txn_tests(void);
void register_radio_state_tests(void);
void register_console_menu_tests(void);
void register_clock_floor_tests(void);
void register_admin_req_tests(void);
void register_trial_tests(void);
void register_log_page_tests(void);
void register_sec2_session_tests(void);
void register_bt_policy_tests(void);
void register_ota_policy_tests(void);
void register_usb_serial_tests(void);
void register_syslog_fmt_tests(void);
void register_e220_tests(void);
void register_vectors_tests(void);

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
    register_proto_msg_tests();
    register_conn_guard_tests();
    register_credit_pacer_tests();
    register_text_pacer_tests();
    register_close_drain_tests();
    register_claim_code_tests();
    register_http_check_tests();
    register_backoff_persist_tests();
    register_restart_policy_tests();
    register_carrier_fields_tests();
    register_info_json_tests();
    register_session_seq_tests();
    register_at_grammar_tests();
    register_at_txn_tests();
    register_radio_state_tests();
    register_console_menu_tests();
    register_clock_floor_tests();
    register_admin_req_tests();
    register_trial_tests();
    register_log_page_tests();
    register_sec2_session_tests();
    register_bt_policy_tests();
    register_ota_policy_tests();
    register_usb_serial_tests();
    register_syslog_fmt_tests();
    register_e220_tests();
    register_vectors_tests();
    return UNITY_END();
}

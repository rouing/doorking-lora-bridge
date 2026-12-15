idf_component_register(
    SRCS
        "src/trigger_scan.c"
        "src/url_host.c"
        "src/backoff.c"
        "src/cfg_validate.c"
        "src/nvs_policy.c"
        "src/proto_msg.c"
        "src/conn_guard.c"
        "src/credit_pacer.c"
        "src/text_pacer.c"
        "src/close_drain.c"
        "src/claim_code.c"
        "src/http_check.c"
        "src/backoff_persist.c"
        "src/restart_policy.c"
        "src/carrier_fields.c"
        "src/info_json.c"
        "src/session_seq.c"
        "src/at_profile.c"
        "src/at_grammar.c"
        "src/at_txn.c"
        "src/radio_state.c"
        "src/console_menu.c"
        "src/clock_floor.c"
        "src/admin_req.c"
        "src/trial.c"
        "src/log_page.c"
        "src/sec2_session.c"
        "src/bt_policy.c"
        "src/ota_policy.c"
        "src/usb_serial.c"
        "src/syslog_fmt.c"
        "src/e220.c"
    INCLUDE_DIRS "include"
)

if(CONFIG_DKS_RADIO_PROFILE_VERIFIED)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE DKS_RADIO_PROFILE_VERIFIED=1)
endif()

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wsign-compare -Wenum-conversion -Werror)

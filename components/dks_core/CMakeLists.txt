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
    INCLUDE_DIRS "include"
)

set(MAIN_SRCS
    "main.c"
    "device_identity.c"
    "config_store.c"
    "log_ring.c"
    "eth_mgr.c"
    "usb_serial_host.c"
    "radio_txn.c"
    "admin.c"
    "ota_mgr.c"
    "ws_link.c"
    "ws_session.c"
    "ws_msg.c"
    "prov_mgr.c"
    "sec2_mgr.c"
    "console.c"
    "console_cmd_net.c"
    "console_cmd_radio.c"
    "console_cmd_diag.c"
    "prov_http.c"
    "restart_gate.c"
    "diag.c"
    "clock_trust.c"
    "net_diag.c"
    "syslog_sink.c"
    "net_watchdog.c"
    "wdt_mutex.c"
)

if(CONFIG_DKS_EXT_LED_GPIO GREATER_EQUAL 0)
    list(APPEND MAIN_SRCS "ext_led.c")
endif()

if(CONFIG_DKS_ENABLE_WIRELESS)
    list(APPEND MAIN_SRCS
        "wifi_mgr.c"
        "prov_ble.c"
        "wifi_eap.c"
    )
endif()

set(MAIN_EMBED_ARGS)
if(DKS_VARIANT STREQUAL "p4-nano")
    list(APPEND MAIN_SRCS "c6_ota.c")
    set(MAIN_EMBED_ARGS EMBED_FILES "${CMAKE_SOURCE_DIR}/build/c6-cp/c6_cp_fw.bin")
endif()

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(CONFIG_DKS_ENABLE_WIRELESS AND NOT (DKS_VARIANT STREQUAL "p4-wifi6" OR DKS_VARIANT STREQUAL "p4-nano"))
        message(FATAL_ERROR "CONFIG_DKS_ENABLE_WIRELESS=y requires DKS_VARIANT=p4-wifi6 or p4-nano (got '${DKS_VARIANT}')")
    endif()
    if(NOT CONFIG_DKS_ENABLE_WIRELESS AND (DKS_VARIANT STREQUAL "p4-wifi6" OR DKS_VARIANT STREQUAL "p4-nano"))
        message(FATAL_ERROR "DKS_VARIANT=${DKS_VARIANT} requires CONFIG_DKS_ENABLE_WIRELESS=y")
    endif()
endif()

idf_component_register(
    SRCS ${MAIN_SRCS}
    INCLUDE_DIRS "." "${CMAKE_CURRENT_BINARY_DIR}"
    EMBED_TXTFILES "setup_page.html"
    ${MAIN_EMBED_ARGS}
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    add_custom_command(
        OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/setup_page_csp.h"
        COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/../tools/gen_setup_csp.py"
                --input "${CMAKE_CURRENT_SOURCE_DIR}/setup_page.html"
                --output "${CMAKE_CURRENT_BINARY_DIR}/setup_page_csp.h"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/setup_page.html"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tools/gen_setup_csp.py"
        COMMENT "Generating setup_page_csp.h from setup_page.html"
        VERBATIM
    )
    add_custom_target(setup_page_csp_gen
        DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/setup_page_csp.h"
    )
    add_dependencies(${COMPONENT_LIB} setup_page_csp_gen)
endif()

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wsign-compare -Wenum-conversion -Werror)

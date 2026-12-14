set(MAIN_SRCS
    "main.c"
    "device_identity.c"
    "config_store.c"
    "log_ring.c"
    "eth_mgr.c"
    "usb_serial_host.c"
    "ws_link.c"
    "ws_session.c"
    "ws_msg.c"
    "prov_mgr.c"
    "prov_serial.c"
    "web_server.c"
)

if(CONFIG_DKS_ENABLE_WIRELESS)
    list(APPEND MAIN_SRCS
        "wifi_mgr.c"
        "prov_ble.c"
    )
endif()

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(CONFIG_DKS_ENABLE_WIRELESS AND NOT DKS_VARIANT STREQUAL "p4-wifi6")
        message(FATAL_ERROR "CONFIG_DKS_ENABLE_WIRELESS=y requires DKS_VARIANT=p4-wifi6 (got '${DKS_VARIANT}')")
    endif()
    if(NOT CONFIG_DKS_ENABLE_WIRELESS AND DKS_VARIANT STREQUAL "p4-wifi6")
        message(FATAL_ERROR "DKS_VARIANT=p4-wifi6 requires CONFIG_DKS_ENABLE_WIRELESS=y")
    endif()
endif()

idf_component_register(
    SRCS ${MAIN_SRCS}
    INCLUDE_DIRS "."
)

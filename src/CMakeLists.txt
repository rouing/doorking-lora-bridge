idf_component_register(
    SRCS
        "main.c"
        "device_identity.c"
        "config_store.c"
        "log_ring.c"
        "eth_mgr.c"
        "wifi_mgr.c"
        "usb_serial_host.c"
        "ws_bridge.c"
        "prov_mgr.c"
        "prov_ble.c"
        "prov_serial.c"
        "web_server.c"
    INCLUDE_DIRS "."
)

#pragma once

#include "sdkconfig.h"

#include "dks_url_host.h"

#define BRIDGE_PROTOCOL_VERSION    1
#define BRIDGE_AUTH_HEADER_NAME    "Authorization"
#define BRIDGE_AUTH_HEADER_PREFIX  "DKS-Bridge "
#if defined(CONFIG_SLAVE_IDF_TARGET_ESP32C6)
#define BRIDGE_BOARD_NAME          "waveshare-esp32-p4-nano"
#elif defined(CONFIG_DKS_ENABLE_WIRELESS)
#define BRIDGE_BOARD_NAME          "waveshare-esp32-p4-nano-wifi6-db"
#else
#define BRIDGE_BOARD_NAME          "waveshare-esp32-p4-poe-eth"
#endif

#ifdef CONFIG_DKS_ENABLE_WIRELESS
#define DKS_WIRELESS_ENABLED       1
#else
#define DKS_WIRELESS_ENABLED       0
#endif

#define BRIDGE_PING_INTERVAL_S     20
#define BRIDGE_IDLE_TIMEOUT_S      60
#define BRIDGE_CHALLENGE_TIMEOUT_S 10
#define BRIDGE_SERIAL_FLUSH_MS     15
#define BRIDGE_CREDIT_INTERVAL_MS  200

#define BRIDGE_MAX_TX_FRAME_BYTES  1024
#define BRIDGE_MAX_RX_FRAME_BYTES  4096
#define BRIDGE_TX_RINGBUF_BYTES    (512 * 1024)

#define BRIDGE_BACKOFF_MIN_S       1
#define BRIDGE_BACKOFF_MAX_S       60
#define BRIDGE_BACKOFF_AUTH_S      300
#define BRIDGE_BACKOFF_REPLACED_S  30

#define BRIDGE_CLOSE_CODE_REPLACED   4002
#define BRIDGE_STATUS_INTERVAL_S     60
#define BRIDGE_STATUS_MIN_INTERVAL_S 10
#define BRIDGE_AUTO_RECOVERY_S       900

/* Provisioning window and identify blink timings */
#define BRIDGE_PROV_BOOT_WINDOW_S   600
#define BRIDGE_PROV_BUTTON_WINDOW_S 120
#define BRIDGE_IDENTIFY_BLINK_MS    5000

/* NimBLE GATT Provisioning Service & Characteristic UUIDs */
#define BRIDGE_BLE_SERVICE_UUID     "d9a40000-7b3c-4f2e-9a1d-6c8e5f102b00"
#define BRIDGE_BLE_CHAR_INFO_UUID   "d9a40001-7b3c-4f2e-9a1d-6c8e5f102b00"
#define BRIDGE_BLE_CHAR_CTRL_UUID   "d9a40002-7b3c-4f2e-9a1d-6c8e5f102b00"

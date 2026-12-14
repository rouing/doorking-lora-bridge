#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "sdkconfig.h"
#include "config_store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BRIDGE_SERVER_STATE_UNKNOWN = 0,
    BRIDGE_SERVER_STATE_PENDING,
    BRIDGE_SERVER_STATE_UNASSIGNED,
    BRIDGE_SERVER_STATE_ASSIGNED,
} bridge_server_state_t;

typedef struct {
    bool connected;
    bool session_open;
    bool sntp_synced;
    bool net_up;
    bool dns_ok;
    bool tls_ok;
    bool server_reached;
    bool authenticated;
    bool serial_ready;
    bridge_server_state_t server_state;
    char last_error[64];
    uint16_t last_close_code;
    int last_http_status;
    uint32_t backoff_s;
    uint64_t rx_bytes;      /* Server -> Serial */
    uint64_t tx_bytes;      /* Serial -> Server */
    uint64_t dropped;
    size_t tx_buf_used;     /* Queued bytes in Server -> Serial ring buffer */
} ws_bridge_status_t;

esp_err_t ws_bridge_init(const bridge_config_t *cfg);
void ws_bridge_get_status(ws_bridge_status_t *out);
bool ws_bridge_is_connected(void);
bool ws_bridge_is_session_open(void);
bool ws_bridge_is_session_active(void);
const char *ws_bridge_server_state_str(bridge_server_state_t state);
const char *ws_bridge_get_server_stage(void);
const char *ws_bridge_get_server_state(void);
bool ws_bridge_is_mandated_wait(void);
esp_err_t ws_bridge_send_admin_result(const char *json, size_t len);
esp_err_t ws_bridge_send_console_auth_start(uint32_t id);
esp_err_t ws_bridge_send_console_gate_assign(uint32_t id, const char *gate_phone);
esp_err_t ws_bridge_send_ota_progress(
    const char *release_id,
    uint32_t bytes_written,
    uint32_t total_bytes,
    uint8_t percent);
esp_err_t ws_bridge_send_ota_result(
    const char *release_id,
    bool ok,
    const char *error,
    bool restarting);

/**
 * Ask the server to start an OTA update ("latest" or an explicit version).
 * Sends {"type":"ota_request","version":...} on the authenticated WebSocket and
 * waits up to 5 s for "ota_request_ack".
 * @param msg_out Receives a human-readable result: "OTA update to vX.Y.Z started..."
 *                on success, or an error string (e.g. "busy", "not_connected").
 * @return ESP_OK if the server accepted the request.
 */
esp_err_t ws_bridge_request_ota(const char *version, char *msg_out, size_t msg_cap);

/* RTC_NOINIT_ATTR persisted backoff & button state (AD-23) */
void ws_bridge_flush_rtc_state(void);
void ws_bridge_clear_rtc_backoff(void);

/* Claim code helpers (UD-F27 = B) */
bool ws_bridge_get_claim_code(char out[10]);
void ws_bridge_zeroize_claim_code(void);
void ws_bridge_regenerate_claim_code(void);

#if CONFIG_DKS_EXT_BTN_GPIO >= 0
void ws_bridge_note_button_press(void);
#endif

#ifdef __cplusplus
}
#endif

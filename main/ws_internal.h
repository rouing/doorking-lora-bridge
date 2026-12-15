#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "dks_claim_code.h"
#include "dks_close_drain.h"
#include "dks_conn_guard.h"
#include "dks_credit_pacer.h"
#include "dks_text_pacer.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "esp_task_wdt.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ws_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WS_SERIAL_WRITE_CHUNK      512
#define WS_SERIAL_WRITE_TIMEOUT_MS 2000
#define WS_SEND_TIMEOUT_MS         2000
#define WS_ERROR_RATE_LIMIT_US     (1000000LL)
#define WS_MIN_VALID_EPOCH         1704067200LL /* 2024-01-01T00:00:00Z */

#define WS_OP_CONT   0x00
#define WS_OP_TEXT   0x01
#define WS_OP_BIN    0x02
#define WS_OP_CLOSE  0x08
#define WS_OP_PING   0x09
#define WS_OP_PONG   0x0A

typedef enum {
    ERR_KIND_OVERFLOW = 0,
    ERR_KIND_SERIAL_UNAVAILABLE = 1,
    ERR_KIND_SERIAL_WRITE_TIMEOUT = 2,
    ERR_KIND_USB_DISCONNECTED = 3,
    ERR_KIND_RADIO_COMMAND_MODE = 4,
    ERR_KIND_MAX
} bridge_err_kind_t;

/* Shared configuration & synchronization primitives (owned by ws_link.c) */
extern char s_server_url[CONFIG_SERVER_URL_MAX];
extern SemaphoreHandle_t s_state_mutex;
extern SemaphoreHandle_t s_ws_send_mutex;
extern SemaphoreHandle_t s_rb_mutex;
extern SemaphoreHandle_t s_text_pacer_mutex;
extern SemaphoreHandle_t s_flush_rx_done_sem;
extern esp_websocket_client_handle_t s_client;

/* Task handles targeted by direct-to-task notifications (replace single-consumer binary semaphores). */
extern TaskHandle_t s_writer_task;      /* ws_serial_writer: ulTaskNotifyTake wake (TX ring has data) */
extern TaskHandle_t s_text_tx_task;     /* ws_text_tx: ulTaskNotifyTake wake (text pacer has work) */
extern TaskHandle_t s_supervisor_task;  /* ws_supervisor: bit-mask notifications below */
#define WS_NOTIFY_BIT_CONN_DONE (1u << 0)
#define WS_NOTIFY_BIT_KICK      (1u << 1)

/* Bounded take loop: keeps the TWDT fed even under heavy mutex contention. */
static inline void ws_mutex_take(SemaphoreHandle_t m)
{
    while (xSemaphoreTake(m, pdMS_TO_TICKS(5000)) != pdTRUE) {
        (void)esp_task_wdt_reset();
    }
}

/* Shared connection / session / metrics state (protected by s_state_mutex) */
extern bool s_connected;
extern bool s_challenge_received;
extern bool s_authenticated;
extern bool s_session_open;
extern bool s_session_closing;
extern uint32_t s_session_id;
extern uint32_t s_session_token;
extern uint32_t s_session_written;
extern bool s_clock_synced;
extern bool s_dns_ok;
extern bool s_tls_ok;
extern bool s_server_reached;
extern bridge_server_state_t s_server_state;
extern uint32_t s_ping_sec;
extern char s_last_error[64];
extern uint32_t s_rx_flush_gen; /* monotonic; bumped (under s_state_mutex) to request an RX drain */
extern bool s_at_matcher_reset;
extern bool s_usb_disconnected_latched;
extern bool s_status_force_immediate;
extern bool s_invalid_id_logged;
extern uint16_t s_last_close_code;
extern int s_last_http_status;
extern uint32_t s_backoff_s;
extern bool s_in_mandated_wait;
extern uint64_t s_rx_bytes;
extern uint64_t s_tx_bytes;
extern uint64_t s_dropped;
extern int64_t s_connected_at_us;
extern int64_t s_last_rx_us;
extern int64_t s_last_err_us[ERR_KIND_MAX];

#if CONFIG_DKS_EXT_BTN_GPIO >= 0
extern int64_t s_pending_button_deadline_us;
#endif

extern dks_conn_guard_t s_conn_guard;
extern dks_credit_pacer_t s_credit_pacer;
extern dks_close_drain_t s_close_drain;
extern dks_text_pacer_t s_text_pacer;

/* ws_link.c helpers */
bool ws_link_is_network_up(void);
void ws_link_get_active_link(bool *is_wifi_out, int *wifi_rssi_out);

/* ws_session.c helpers */
esp_err_t ws_session_init_ringbuf(void);
void tx_rb_clear(void);
size_t tx_rb_used(void);
size_t tx_rb_push(const uint8_t *data, size_t len);
size_t tx_rb_pop(uint8_t *dst, size_t max_len);
void handle_binary_chunk(const uint8_t *data, size_t len);
void ws_serial_writer_task(void *arg);
void ws_serial_reader_task(void *arg);

/* ws_msg.c helpers */
bool ws_send_text_locked(const char *text, size_t len);
bool ws_send_bin_locked(const uint8_t *data, size_t len);
bool ws_msg_enqueue_text(dks_text_prio_t prio, const char *text, size_t len);
bool ws_msg_enqueue_cjson(dks_text_prio_t prio, cJSON *root);
void ws_text_tx_task(void *arg);
void ws_bridge_append_features(cJSON *features);
void ws_bridge_populate_features(cJSON *features);
void send_hello_msg(void);
void send_status_msg(bool serial_ready);
void send_session_ack(uint32_t session_id, const char *state);
void send_credit_msg(uint32_t session_id, uint32_t written);
void send_final_credit_msg(uint32_t session_id, uint32_t written);
void ws_msg_drop_pending_credit(void);
void report_data_loss(bridge_err_kind_t kind, uint64_t lost_bytes);
void handle_control_json(const char *json_str);
void ws_msg_on_connected(void);
void ws_link_on_ota_request_ack(bool ok, const char *version, const char *error);
void ws_msg_claim_init(void);

#ifdef __cplusplus
}
#endif

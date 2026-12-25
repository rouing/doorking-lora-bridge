#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    USB_SERIAL_OWNER_NONE = 0,
    USB_SERIAL_OWNER_SESSION,
    USB_SERIAL_OWNER_RCT,
} usb_serial_owner_t;

typedef struct {
    bool attached;
    bool connected;
    uint16_t vid;
    uint16_t pid;
    uint32_t baud_rate;
    uint8_t data_bits;
    uint8_t parity;
    uint8_t stop_bits;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
    uint32_t rx_overflow_drops;
    uint32_t unplug_count;
} usb_host_status_t;

esp_err_t usb_serial_host_init(void);
esp_err_t usb_serial_host_acquire(usb_serial_owner_t owner, uint32_t *token_out);
void usb_serial_host_release(uint32_t token);
/* RCT-only: temporarily change line coding to `baud` 8N1. Caller MUST restore DKS_FIXED_BAUD_RATE before release. */
esp_err_t usb_serial_host_set_baud(uint32_t token, uint32_t baud);
void usb_serial_host_request_line_recovery(uint32_t token);
esp_err_t usb_serial_host_write(uint32_t token, const uint8_t *data, size_t len, uint32_t timeout_ms);
usb_serial_owner_t usb_serial_host_get_owner(void);
bool usb_serial_host_txn_active(void);
bool usb_serial_host_is_token_connected(uint32_t token);

StreamBufferHandle_t usb_serial_host_get_rx_stream(void);

size_t usb_serial_host_rct_read(uint32_t token, uint8_t *out, size_t max_len, uint32_t timeout_ms);
void usb_serial_host_rct_flush(uint32_t token);

void usb_serial_host_get_timings(int64_t *last_rx_ms, int64_t *last_tx_ms, int64_t *open_ms);
void usb_serial_host_get_status(usb_host_status_t *out);

#ifdef __cplusplus
}
#endif

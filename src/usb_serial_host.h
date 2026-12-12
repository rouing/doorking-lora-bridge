#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "config_store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool connected;
    uint16_t vid;
    uint16_t pid;
    uint32_t baud_rate;
    uint8_t data_bits;
    uint8_t parity;
    uint8_t stop_bits;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
} usb_host_status_t;

esp_err_t usb_serial_host_init(const bridge_config_t *cfg);
StreamBufferHandle_t usb_serial_host_get_rx_stream(void);
size_t usb_serial_host_read(uint8_t *buf, size_t max_len, uint32_t timeout_ms);
void usb_serial_host_flush_rx(void);
esp_err_t usb_serial_host_write(const uint8_t *data, size_t len, uint32_t timeout_ms);
esp_err_t usb_serial_host_at_transact(const uint8_t *tx, size_t tx_len,
                                      uint8_t *rx_buf, size_t rx_buf_size,
                                      size_t *rx_len_out, uint32_t wait_ms);
esp_err_t usb_serial_host_apply_line_coding(uint32_t baud, uint8_t data_bits, uint8_t parity, uint8_t stop_bits);
bool usb_serial_host_is_at_mode(void);
void usb_serial_host_get_status(usb_host_status_t *out);

#ifdef __cplusplus
}
#endif

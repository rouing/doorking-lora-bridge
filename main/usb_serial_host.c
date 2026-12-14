#include "usb_serial_host.h"

#include <inttypes.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "usb/cdc_acm_host.h"
#include "usb/usb_host.h"

static const char *TAG = "usb_serial_host";

#define USB_RX_STREAM_SIZE   4096
#define USB_CDC_BUF_SIZE     512
#define USB_OPEN_TIMEOUT_MS  1000

static SemaphoreHandle_t s_dev_mutex = NULL;
static SemaphoreHandle_t s_disconn_sem = NULL;
static SemaphoreHandle_t s_at_mutex = NULL;
static SemaphoreHandle_t s_at_rx_sem = NULL;
static StreamBufferHandle_t s_rx_stream = NULL;
static portMUX_TYPE s_stats_lock = portMUX_INITIALIZER_UNLOCKED;

static bool s_at_mode = false;
static uint8_t *s_at_buf = NULL;
static size_t s_at_buf_cap = 0;
static size_t s_at_buf_len = 0;
static int64_t s_at_last_rx_us = 0;

static cdc_acm_dev_hdl_t s_cdc_dev = NULL;
static bool s_connected = false;
static uint16_t s_cfg_vid = 0;
static uint16_t s_cfg_pid = 0;
static uint16_t s_last_seen_vid = 0;
static uint16_t s_last_seen_pid = 0;
static uint16_t s_active_vid = 0;
static uint16_t s_active_pid = 0;

static uint32_t s_baud_rate = CONFIG_DEFAULT_BAUD_RATE;
static uint8_t s_data_bits = CONFIG_DEFAULT_DATA_BITS;
static uint8_t s_parity = CONFIG_DEFAULT_PARITY;
static uint8_t s_stop_bits = CONFIG_DEFAULT_STOP_BITS;

static uint64_t s_rx_bytes = 0;
static uint64_t s_tx_bytes = 0;

static void new_dev_cb(usb_device_handle_t usb_dev)
{
    const usb_device_desc_t *dev_desc = NULL;
    if (usb_host_get_device_descriptor(usb_dev, &dev_desc) == ESP_OK && dev_desc != NULL) {
        portENTER_CRITICAL(&s_stats_lock);
        s_last_seen_vid = dev_desc->idVendor;
        s_last_seen_pid = dev_desc->idProduct;
        portEXIT_CRITICAL(&s_stats_lock);
        ESP_LOGI(TAG, "USB device attached: VID=0x%04X PID=0x%04X", dev_desc->idVendor, dev_desc->idProduct);
    }
}

static bool handle_rx(const uint8_t *data, size_t data_len, void *user_arg)
{
    (void)user_arg;
    if (data == NULL || data_len == 0) {
        return true;
    }

    bool captured = false;
    portENTER_CRITICAL(&s_stats_lock);
    s_rx_bytes += data_len;
    if (s_at_mode) {
        captured = true;
        if (s_at_buf != NULL && s_at_buf_len < s_at_buf_cap) {
            size_t avail = s_at_buf_cap - s_at_buf_len;
            size_t to_copy = data_len < avail ? data_len : avail;
            memcpy(s_at_buf + s_at_buf_len, data, to_copy);
            s_at_buf_len += to_copy;
        }
        s_at_last_rx_us = esp_timer_get_time();
    }
    portEXIT_CRITICAL(&s_stats_lock);

    if (captured) {
        if (s_at_rx_sem) {
            xSemaphoreGive(s_at_rx_sem);
        }
        return true;
    }

    size_t sent = xStreamBufferSend(s_rx_stream, data, data_len, 0);
    if (sent < data_len) {
        ESP_LOGW(TAG, "USB RX stream overflow: dropped %u bytes", (unsigned)(data_len - sent));
    }
    return true;
}

static void handle_event(const cdc_acm_host_dev_event_data_t *event, void *user_arg)
{
    (void)user_arg;
    switch (event->type) {
    case CDC_ACM_HOST_ERROR:
        ESP_LOGE(TAG, "CDC-ACM error: %d", event->data.error);
        break;
    case CDC_ACM_HOST_DEVICE_DISCONNECTED:
        ESP_LOGW(TAG, "USB CDC-ACM device disconnected");
        xSemaphoreGive(s_disconn_sem);
        break;
    case CDC_ACM_HOST_SERIAL_STATE:
        ESP_LOGD(TAG, "Serial state: 0x%04X", event->data.serial_state.val);
        break;
    default:
        break;
    }
}

static void usb_host_lib_task(void *arg)
{
    (void)arg;
    while (true) {
        uint32_t event_flags = 0;
        esp_err_t err = usb_host_lib_handle_events(portMAX_DELAY, &event_flags);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "usb_host_lib_handle_events: %s", esp_err_to_name(err));
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            (void)usb_host_device_free_all();
        }
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE) {
            ESP_LOGD(TAG, "All USB devices freed");
        }
    }
}

static void usb_device_task(void *arg)
{
    (void)arg;

    const cdc_acm_host_device_config_t dev_cfg = {
        .connection_timeout_ms = USB_OPEN_TIMEOUT_MS,
        .out_buffer_size = USB_CDC_BUF_SIZE,
        .in_buffer_size = USB_CDC_BUF_SIZE,
        .user_arg = NULL,
        .event_cb = handle_event,
        .data_cb = handle_rx,
    };

    while (true) {
        uint16_t target_vid = s_cfg_vid ? s_cfg_vid : CDC_HOST_ANY_VID;
        uint16_t target_pid = s_cfg_pid ? s_cfg_pid : CDC_HOST_ANY_PID;

        cdc_acm_dev_hdl_t dev = NULL;
        esp_err_t err = cdc_acm_host_open(target_vid, target_pid, 0, &dev_cfg, &dev);
        if (err != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        /* Clear any stale disconnect signal before exposing handle */
        (void)xSemaphoreTake(s_disconn_sem, 0);

        xSemaphoreTake(s_dev_mutex, portMAX_DELAY);
        s_cdc_dev = dev;
        s_connected = true;

        portENTER_CRITICAL(&s_stats_lock);
        uint16_t seen_vid = s_last_seen_vid;
        uint16_t seen_pid = s_last_seen_pid;
        portEXIT_CRITICAL(&s_stats_lock);

        s_active_vid = s_cfg_vid ? s_cfg_vid : seen_vid;
        s_active_pid = s_cfg_pid ? s_cfg_pid : seen_pid;

        cdc_acm_line_coding_t lc = {
            .dwDTERate = s_baud_rate,
            .bCharFormat = s_stop_bits,
            .bParityType = s_parity,
            .bDataBits = s_data_bits,
        };
        err = cdc_acm_host_line_coding_set(dev, &lc);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "line_coding_set failed: %s", esp_err_to_name(err));
        }

        err = cdc_acm_host_set_control_line_state(dev, true, true);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "set_control_line_state(DTR+RTS) failed: %s", esp_err_to_name(err));
        }
        xSemaphoreGive(s_dev_mutex);

        ESP_LOGI(TAG, "CDC-ACM opened (VID=0x%04X PID=0x%04X) at %" PRIu32 " %u%c%u",
                 s_active_vid,
                 s_active_pid,
                 s_baud_rate,
                 s_data_bits,
                 s_parity == 0 ? 'N' : (s_parity == 1 ? 'O' : 'E'),
                 s_stop_bits == 2 ? 2 : 1);

        /* Wait until disconnect event */
        xSemaphoreTake(s_disconn_sem, portMAX_DELAY);

        xSemaphoreTake(s_dev_mutex, portMAX_DELAY);
        if (s_cdc_dev != NULL) {
            (void)cdc_acm_host_close(s_cdc_dev);
            s_cdc_dev = NULL;
        }
        s_connected = false;
        s_active_vid = 0;
        s_active_pid = 0;
        xSemaphoreGive(s_dev_mutex);

        ESP_LOGI(TAG, "CDC-ACM closed; waiting for replug...");
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

esp_err_t usb_serial_host_init(const bridge_config_t *cfg)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    s_cfg_vid = cfg->usb_vid;
    s_cfg_pid = cfg->usb_pid;
    s_baud_rate = cfg->baud_rate;
    s_data_bits = cfg->data_bits;
    s_parity = cfg->parity;
    s_stop_bits = cfg->stop_bits;

    s_dev_mutex = xSemaphoreCreateMutex();
    s_disconn_sem = xSemaphoreCreateBinary();
    s_at_mutex = xSemaphoreCreateMutex();
    s_at_rx_sem = xSemaphoreCreateBinary();
    s_rx_stream = xStreamBufferCreate(USB_RX_STREAM_SIZE, 1);
    if (!s_dev_mutex || !s_disconn_sem || !s_at_mutex || !s_at_rx_sem || !s_rx_stream) {
        return ESP_ERR_NO_MEM;
    }

    const usb_host_config_t host_cfg = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
        /* C-29: explicitly select ESP32-P4 USB 2.0 HS OTG peripheral 0 */
        .peripheral_map = BIT0,
    };
    esp_err_t err = usb_host_install(&host_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "usb_host_install failed: %s", esp_err_to_name(err));
        return err;
    }

    BaseType_t ok = xTaskCreate(usb_host_lib_task, "usb_host_lib", 4096, NULL, 10, NULL);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    err = cdc_acm_host_install(NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "cdc_acm_host_install failed: %s", esp_err_to_name(err));
        return err;
    }

    (void)cdc_acm_host_register_new_dev_callback(new_dev_cb);

    ok = xTaskCreate(usb_device_task, "usb_cdc_mgr", 4096, NULL, 8, NULL);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

StreamBufferHandle_t usb_serial_host_get_rx_stream(void)
{
    return s_rx_stream;
}

size_t usb_serial_host_read(uint8_t *buf, size_t max_len, uint32_t timeout_ms)
{
    if (!buf || max_len == 0 || !s_rx_stream) {
        return 0;
    }
    return xStreamBufferReceive(s_rx_stream, buf, max_len, pdMS_TO_TICKS(timeout_ms));
}

void usb_serial_host_flush_rx(void)
{
    if (!s_rx_stream) {
        return;
    }
    uint8_t drain[128];
    while (xStreamBufferReceive(s_rx_stream, drain, sizeof(drain), 0) > 0) {
        /* discard */
    }
}

esp_err_t usb_serial_host_write(const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    if (!data || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_dev_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    if (xSemaphoreTake(s_dev_mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    if (s_cdc_dev == NULL) {
        xSemaphoreGive(s_dev_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = ESP_OK;
    size_t offset = 0;
    while (offset < len) {
        size_t chunk = len - offset;
        if (chunk > USB_CDC_BUF_SIZE) {
            chunk = USB_CDC_BUF_SIZE;
        }
        err = cdc_acm_host_data_tx_blocking(s_cdc_dev, data + offset, chunk, timeout_ms);
        if (err != ESP_OK) {
            break;
        }
        offset += chunk;
    }

    xSemaphoreGive(s_dev_mutex);

    if (offset > 0) {
        portENTER_CRITICAL(&s_stats_lock);
        s_tx_bytes += offset;
        portEXIT_CRITICAL(&s_stats_lock);
    }

    return err;
}

esp_err_t usb_serial_host_at_transact(const uint8_t *tx, size_t tx_len,
                                      uint8_t *rx_buf, size_t rx_buf_size,
                                      size_t *rx_len_out, uint32_t wait_ms)
{
    if (!tx || tx_len == 0 || !rx_buf || rx_buf_size == 0 || !rx_len_out) {
        return ESP_ERR_INVALID_ARG;
    }
    *rx_len_out = 0;

    if (!s_at_mutex || !s_at_rx_sem || !s_dev_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    if (wait_ms == 0) {
        wait_ms = 400;
    } else if (wait_ms > 2000) {
        wait_ms = 2000;
    }

    if (xSemaphoreTake(s_at_mutex, pdMS_TO_TICKS(3000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    xSemaphoreTake(s_dev_mutex, portMAX_DELAY);
    bool connected = (s_connected && s_cdc_dev != NULL);
    xSemaphoreGive(s_dev_mutex);
    if (!connected) {
        xSemaphoreGive(s_at_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    /* Enter exclusive AT-capture mode and drain any stale bytes before TX */
    (void)xSemaphoreTake(s_at_rx_sem, 0);
    portENTER_CRITICAL(&s_stats_lock);
    s_at_buf = rx_buf;
    s_at_buf_cap = rx_buf_size;
    s_at_buf_len = 0;
    s_at_last_rx_us = 0;
    s_at_mode = true;
    portEXIT_CRITICAL(&s_stats_lock);

    usb_serial_host_flush_rx();

    portENTER_CRITICAL(&s_stats_lock);
    s_at_buf_len = 0;
    s_at_last_rx_us = 0;
    portEXIT_CRITICAL(&s_stats_lock);
    (void)xSemaphoreTake(s_at_rx_sem, 0);

    esp_err_t err = usb_serial_host_write(tx, tx_len, 1000);
    if (err != ESP_OK) {
        portENTER_CRITICAL(&s_stats_lock);
        s_at_mode = false;
        s_at_buf = NULL;
        s_at_buf_cap = 0;
        s_at_buf_len = 0;
        portEXIT_CRITICAL(&s_stats_lock);
        xSemaphoreGive(s_at_mutex);
        return err;
    }

    const int64_t deadline_us = esp_timer_get_time() + (int64_t)wait_ms * 1000LL;
    const int64_t idle_gap_us = 120LL * 1000LL;

    while (true) {
        int64_t now_us = esp_timer_get_time();
        if (now_us >= deadline_us) {
            break;
        }

        portENTER_CRITICAL(&s_stats_lock);
        size_t cur_len = s_at_buf_len;
        int64_t last_rx = s_at_last_rx_us;
        portEXIT_CRITICAL(&s_stats_lock);

        if (cur_len >= rx_buf_size) {
            break;
        }
        if (cur_len > 0 && last_rx > 0 && (now_us - last_rx) >= idle_gap_us) {
            break;
        }

        int64_t rem_us = deadline_us - now_us;
        if (cur_len > 0 && last_rx > 0) {
            int64_t idle_rem_us = (last_rx + idle_gap_us) - now_us;
            if (idle_rem_us < rem_us) {
                rem_us = idle_rem_us;
            }
        }
        uint32_t sleep_ms = (uint32_t)((rem_us + 999) / 1000);
        if (sleep_ms == 0) {
            sleep_ms = 1;
        } else if (sleep_ms > 50) {
            sleep_ms = 50;
        }
        (void)xSemaphoreTake(s_at_rx_sem, pdMS_TO_TICKS(sleep_ms));
    }

    portENTER_CRITICAL(&s_stats_lock);
    *rx_len_out = s_at_buf_len;
    s_at_mode = false;
    s_at_buf = NULL;
    s_at_buf_cap = 0;
    s_at_buf_len = 0;
    portEXIT_CRITICAL(&s_stats_lock);

    xSemaphoreGive(s_at_mutex);
    return ESP_OK;
}

esp_err_t usb_serial_host_apply_line_coding(uint32_t baud, uint8_t data_bits, uint8_t parity, uint8_t stop_bits)
{
    if (!s_dev_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_dev_mutex, portMAX_DELAY);
    s_baud_rate = baud;
    s_data_bits = data_bits;
    s_parity = parity;
    s_stop_bits = stop_bits;

    esp_err_t err = ESP_OK;
    if (s_cdc_dev != NULL) {
        cdc_acm_line_coding_t lc = {
            .dwDTERate = baud,
            .bCharFormat = stop_bits,
            .bParityType = parity,
            .bDataBits = data_bits,
        };
        err = cdc_acm_host_line_coding_set(s_cdc_dev, &lc);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Updated live line coding: %" PRIu32 " %u%c%u",
                     baud,
                     data_bits,
                     parity == 0 ? 'N' : (parity == 1 ? 'O' : 'E'),
                     stop_bits == 2 ? 2 : 1);
        } else {
            ESP_LOGW(TAG, "Failed updating live line coding: %s", esp_err_to_name(err));
        }
    }
    xSemaphoreGive(s_dev_mutex);
    return err;
}

bool usb_serial_host_is_at_mode(void)
{
    portENTER_CRITICAL(&s_stats_lock);
    bool active = s_at_mode;
    portEXIT_CRITICAL(&s_stats_lock);
    return active;
}

void usb_serial_host_get_status(usb_host_status_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!s_dev_mutex) {
        return;
    }

    xSemaphoreTake(s_dev_mutex, portMAX_DELAY);
    out->connected = s_connected;
    out->vid = s_active_vid;
    out->pid = s_active_pid;
    out->baud_rate = s_baud_rate;
    out->data_bits = s_data_bits;
    out->parity = s_parity;
    out->stop_bits = s_stop_bits;
    xSemaphoreGive(s_dev_mutex);

    portENTER_CRITICAL(&s_stats_lock);
    out->rx_bytes = s_rx_bytes;
    out->tx_bytes = s_tx_bytes;
    portEXIT_CRITICAL(&s_stats_lock);
}

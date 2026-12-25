#include "usb_serial_host.h"

#include <inttypes.h>
#include <string.h>
#include "dks_cfg_validate.h"
#include "dks_usb_serial.h"
#include "esp_log.h"
#include "wdt_mutex.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "radio_txn.h"
#include "restart_gate.h"
#include "usb/cdc_acm_host.h"
#include "usb/usb_host.h"

static const char *TAG = "usb_serial_host";

#define USB_RX_STREAM_SIZE 4096
#define USB_RCT_STREAM_SIZE 2048
#define USB_CDC_BUF_SIZE 512
#define USB_OPEN_TIMEOUT_MS 250

static const dks_usb_allow_entry_t s_usb_allowlist[] = {
    {CONFIG_DKS_USB_VID, CONFIG_DKS_USB_PID, DKS_USB_DRV_CDC_ACM, "CH343"},
#if CONFIG_DKS_USB_CP210X_ENABLE
    {CONFIG_DKS_USB_CP210X_VID, CONFIG_DKS_USB_CP210X_PID, DKS_USB_DRV_CP210X, "CP210x"},
#endif
};

static SemaphoreHandle_t s_dev_mutex = NULL;
/* Direct-to-task notification bits for usb_device_task (replaces two binary semaphores).
 * BIT_ATTACH: signaled by new_dev_cb on an allowlisted attach so the manager sleeps instead of polling.
 * BIT_DISCONN: physical removal only. BIT_RELINE: re-apply line coding on the open handle. */
#define USB_NOTIFY_BIT_DISCONN (1u << 0)
#define USB_NOTIFY_BIT_ATTACH (1u << 1)
#define USB_NOTIFY_BIT_RELINE (1u << 2)
static TaskHandle_t s_usb_dev_task = NULL;
static StreamBufferHandle_t s_rx_stream = NULL;
static StreamBufferHandle_t s_rct_stream = NULL;
static portMUX_TYPE s_stats_lock = portMUX_INITIALIZER_UNLOCKED;

static usb_serial_owner_t s_owner = USB_SERIAL_OWNER_NONE;
static uint32_t s_owner_token = 0;
static uint32_t s_next_token = 0;
static bool s_write_in_flight = false;
static bool s_release_pending = false;
static uint32_t s_conn_epoch = 0;
static uint32_t s_owner_epoch = 0;

static cdc_acm_dev_hdl_t s_cdc_dev = NULL;
static bool s_attached = false;
static bool s_connected = false;
static uint16_t s_active_vid = 0;
static uint16_t s_active_pid = 0;
static dks_usb_drv_t s_active_drv = DKS_USB_DRV_CDC_ACM;

static const uint32_t s_baud_rate = DKS_FIXED_BAUD_RATE;
static const uint8_t s_data_bits = DKS_FIXED_DATA_BITS;
static const uint8_t s_parity = DKS_FIXED_PARITY;
static const uint8_t s_stop_bits = DKS_FIXED_STOP_BITS;

static uint64_t s_rx_bytes = 0;
static uint64_t s_tx_bytes = 0;
static uint32_t s_rx_overflow_drops = 0;
static uint32_t s_unplug_count = 0;
static int64_t s_last_rx_ms = 0;
static int64_t s_last_tx_ms = 0;
static int64_t s_open_ms = 0;

static void new_dev_cb(usb_device_handle_t usb_dev)
{
    const usb_device_desc_t *dev_desc = NULL;
    if (usb_host_get_device_descriptor(usb_dev, &dev_desc) == ESP_OK && dev_desc != NULL) {
        const dks_usb_allow_entry_t *match =
            dks_usb_allowlist_match(s_usb_allowlist, sizeof(s_usb_allowlist) / sizeof(s_usb_allowlist[0]),
                                    dev_desc->idVendor, dev_desc->idProduct);
        if (match != NULL) {
            ESP_LOGI(TAG, "USB device attached (%s): VID=0x%04X PID=0x%04X", match->name, dev_desc->idVendor,
                     dev_desc->idProduct);
            if (s_usb_dev_task != NULL) {
                (void)xTaskNotify(s_usb_dev_task, USB_NOTIFY_BIT_ATTACH, eSetBits);
            }
        } else {
            ESP_LOGW(TAG, "Ignoring non-allowlisted USB device: VID=0x%04X PID=0x%04X", dev_desc->idVendor,
                     dev_desc->idProduct);
        }
    }
}

static esp_err_t cp210x_configure(cdc_acm_dev_hdl_t dev, uint32_t baud, uint8_t data_bits, uint8_t parity,
                                  uint8_t stop_bits)
{
    esp_err_t err =
        cdc_acm_host_send_custom_request(dev, DKS_CP210X_REQ_TYPE_OUT, DKS_CP210X_REQ_IFC_ENABLE, 0x0001U, 0, 0, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CP210x IFC_ENABLE failed: %s", esp_err_to_name(err));
        return err;
    }

    uint8_t baud_le[4];
    dks_cp210x_encode_baud_le(baud, baud_le);
    err = cdc_acm_host_send_custom_request(dev, DKS_CP210X_REQ_TYPE_OUT, DKS_CP210X_REQ_SET_BAUDRATE, 0, 0,
                                           sizeof(baud_le), baud_le);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CP210x SET_BAUDRATE failed: %s", esp_err_to_name(err));
        return err;
    }

    uint16_t line_ctl = dks_cp210x_encode_line_ctl(data_bits, parity, stop_bits);
    err = cdc_acm_host_send_custom_request(dev, DKS_CP210X_REQ_TYPE_OUT, DKS_CP210X_REQ_SET_LINE_CTL, line_ctl, 0, 0,
                                           NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CP210x SET_LINE_CTL failed: %s", esp_err_to_name(err));
        return err;
    }

    uint16_t mhs = dks_cp210x_encode_mhs(true, true);
    err = cdc_acm_host_send_custom_request(dev, DKS_CP210X_REQ_TYPE_OUT, DKS_CP210X_REQ_SET_MHS, mhs, 0, 0, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CP210x SET_MHS failed: %s", esp_err_to_name(err));
        return err;
    }

    return ESP_OK;
}

/* s_dev_mutex held. */
static esp_err_t line_apply(cdc_acm_dev_hdl_t dev, dks_usb_drv_t drv, uint32_t baud)
{
    if (drv == DKS_USB_DRV_CP210X) {
        return cp210x_configure(dev, baud, s_data_bits, s_parity, s_stop_bits);
    }
    const cdc_acm_line_coding_t lc = {
        .dwDTERate = baud,
        .bCharFormat = s_stop_bits,
        .bParityType = s_parity,
        .bDataBits = s_data_bits,
    };
    return cdc_acm_host_line_coding_set(dev, &lc);
}

/*
 * AD-16: handle_rx reads owner under s_stats_lock ONLY, copies without waiting,
 * takes NO mutex, and writes NO log line.
 */
static bool handle_rx(const uint8_t *data, size_t data_len, void *user_arg)
{
    (void)user_arg;
    if (data == NULL || data_len == 0) {
        return true;
    }

    int64_t now_ms = esp_timer_get_time() / 1000LL;
    portENTER_CRITICAL(&s_stats_lock);
    s_rx_bytes += data_len;
    s_last_rx_ms = now_ms;
    usb_serial_owner_t owner = s_owner;
    portEXIT_CRITICAL(&s_stats_lock);

    if (owner == USB_SERIAL_OWNER_SESSION && s_rx_stream != NULL) {
        size_t sent = xStreamBufferSend(s_rx_stream, data, data_len, 0);
        if (sent < data_len) {
            portENTER_CRITICAL(&s_stats_lock);
            s_rx_overflow_drops += (uint32_t)(data_len - sent);
            portEXIT_CRITICAL(&s_stats_lock);
        }
    } else if (owner == USB_SERIAL_OWNER_RCT && s_rct_stream != NULL) {
        size_t sent = xStreamBufferSend(s_rct_stream, data, data_len, 0);
        if (sent < data_len) {
            portENTER_CRITICAL(&s_stats_lock);
            s_rx_overflow_drops += (uint32_t)(data_len - sent);
            portEXIT_CRITICAL(&s_stats_lock);
        }
    }
    /* When owner == USB_SERIAL_OWNER_NONE, discard RX bytes. */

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
        if (s_usb_dev_task != NULL) {
            (void)xTaskNotify(s_usb_dev_task, USB_NOTIFY_BIT_DISCONN, eSetBits);
        }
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
        esp_err_t err = usb_host_lib_handle_events(pdMS_TO_TICKS(5000), &event_flags);
        if (err == ESP_ERR_TIMEOUT) {
            continue;
        }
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
        /* Clear any stale disconnect signal BEFORE open so a disconnect during/right after open is never lost */
        uint32_t notify_bits = 0;
        (void)xTaskNotifyWait(0, UINT32_MAX, &notify_bits, 0);

        cdc_acm_dev_hdl_t dev = NULL;
        const dks_usb_allow_entry_t *matched = NULL;
        for (size_t i = 0; i < sizeof(s_usb_allowlist) / sizeof(s_usb_allowlist[0]); i++) {
            const dks_usb_allow_entry_t *entry = &s_usb_allowlist[i];
            esp_err_t err = ESP_ERR_NOT_SUPPORTED;
            if (entry->drv == DKS_USB_DRV_CDC_ACM) {
                err = cdc_acm_host_open(entry->vid, entry->pid, 0, &dev_cfg, &dev);
            } else if (entry->drv == DKS_USB_DRV_CP210X) {
                err = cdc_acm_host_open_vendor_specific(entry->vid, entry->pid, 0, &dev_cfg, &dev);
            }
            if (err == ESP_OK && dev != NULL) {
                matched = entry;
                break;
            }
        }
        if (matched == NULL) {
            /* No stick attached: sleep until new_dev_cb signals an attach (5 s safety re-poll). */
            (void)xTaskNotifyWait(0, UINT32_MAX, &notify_bits, pdMS_TO_TICKS(5000));
            continue;
        }

        portENTER_CRITICAL(&s_stats_lock);
        s_attached = true;
        portEXIT_CRITICAL(&s_stats_lock);

        uint32_t backoff_ms = 250U;
        notify_bits = 0;
        while ((notify_bits & USB_NOTIFY_BIT_DISCONN) == 0U) {
            if (!wdt_mutex_take_for(s_dev_mutex, WDT_MUTEX_DEFAULT_SLICES, "s_dev_mutex")) {
                dks_restart_force_now(DKS_RESTART_REASON_AUTO_RECOVERY);
                return;
            }
            s_cdc_dev = dev;
            esp_err_t cfg_err = line_apply(dev, matched->drv, s_baud_rate);
            if (cfg_err == ESP_OK) {
                if (matched->drv == DKS_USB_DRV_CDC_ACM) {
                    esp_err_t err = cdc_acm_host_set_control_line_state(dev, true, true);
                    if (err != ESP_OK) {
                        ESP_LOGW(TAG, "set_control_line_state(DTR+RTS) failed: %s", esp_err_to_name(err));
                    }
                }
                portENTER_CRITICAL(&s_stats_lock);
                s_conn_epoch++;
                s_connected = true;
                s_active_vid = matched->vid;
                s_active_pid = matched->pid;
                s_active_drv = matched->drv;
                s_open_ms = esp_timer_get_time() / 1000LL;
                portEXIT_CRITICAL(&s_stats_lock);
            }
            xSemaphoreGive(s_dev_mutex);

            notify_bits = 0;
            if (cfg_err != ESP_OK) {
                /* Never close here: EP0 may still own the control transfer (usbh_dev_close asserts). */
                ESP_LOGW(TAG, "line setup failed: %s; retrying", esp_err_to_name(cfg_err));
                (void)xTaskNotifyWait(0, UINT32_MAX, &notify_bits, pdMS_TO_TICKS(backoff_ms));
                backoff_ms = (backoff_ms >= 2000U) ? 4000U : backoff_ms * 2U;
                continue;
            }
            backoff_ms = 250U;
            ESP_LOGI(TAG, "USB serial opened (%s, VID=0x%04X PID=0x%04X) at %" PRIu32 " %u%c%u", matched->name,
                     matched->vid, matched->pid, s_baud_rate, s_data_bits,
                     s_parity == 0 ? 'N' : (s_parity == 1 ? 'O' : 'E'), s_stop_bits == 2 ? 2 : 1);
            while ((notify_bits & (USB_NOTIFY_BIT_DISCONN | USB_NOTIFY_BIT_RELINE)) == 0U) {
                (void)xTaskNotifyWait(0, UINT32_MAX, &notify_bits, pdMS_TO_TICKS(5000));
            }
        }

        if (!wdt_mutex_take_for(s_dev_mutex, WDT_MUTEX_DEFAULT_SLICES, "s_dev_mutex")) {
            /* Restart rather than leave the disconnected handle published or close it unlocked. */
            dks_restart_force_now(DKS_RESTART_REASON_AUTO_RECOVERY);
            return;
        }
        if (s_cdc_dev != NULL) {
            (void)cdc_acm_host_close(s_cdc_dev);
            s_cdc_dev = NULL;
        }
        portENTER_CRITICAL(&s_stats_lock);
        s_conn_epoch++;
        s_attached = false;
        s_connected = false;
        s_active_vid = 0;
        s_active_pid = 0;
        s_open_ms = 0;
        s_unplug_count++;
        portEXIT_CRITICAL(&s_stats_lock);
        xSemaphoreGive(s_dev_mutex);

        radio_txn_on_usb_disconnect();

        ESP_LOGI(TAG, "CDC-ACM closed; waiting for replug...");
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

esp_err_t usb_serial_host_init(void)
{
    s_dev_mutex = xSemaphoreCreateMutex();
    s_rx_stream = xStreamBufferCreate(USB_RX_STREAM_SIZE, 1);
    s_rct_stream = xStreamBufferCreate(USB_RCT_STREAM_SIZE, 1);
    if (!s_dev_mutex || !s_rx_stream || !s_rct_stream) {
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

    ok = xTaskCreate(usb_device_task, "usb_cdc_mgr", 4096, NULL, 8, &s_usb_dev_task);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

esp_err_t usb_serial_host_acquire(usb_serial_owner_t owner, uint32_t *token_out)
{
    if ((owner != USB_SERIAL_OWNER_SESSION && owner != USB_SERIAL_OWNER_RCT) || token_out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *token_out = 0;

    if (!s_dev_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    /* AD-16: zero-wait take of s_dev_mutex */
    if (xSemaphoreTake(s_dev_mutex, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t res = ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_stats_lock);
    if (s_connected && s_owner == USB_SERIAL_OWNER_NONE && !s_write_in_flight && !s_release_pending) {
        s_next_token++;
        if (s_next_token == 0) {
            s_next_token = 1;
        }
        s_owner = owner;
        s_owner_token = s_next_token;
        s_owner_epoch = s_conn_epoch;
        *token_out = s_owner_token;
        res = ESP_OK;
    }
    portEXIT_CRITICAL(&s_stats_lock);

    xSemaphoreGive(s_dev_mutex);
    return res;
}

void usb_serial_host_release(uint32_t token)
{
    if (token == 0) {
        return;
    }

    portENTER_CRITICAL(&s_stats_lock);
    if (s_owner != USB_SERIAL_OWNER_NONE && s_owner_token == token) {
        s_owner_token = 0;
        if (s_write_in_flight) {
            s_release_pending = true;
        } else {
            s_owner = USB_SERIAL_OWNER_NONE;
            s_owner_epoch = 0;
            s_release_pending = false;
        }
    }
    portEXIT_CRITICAL(&s_stats_lock);
}

esp_err_t usb_serial_host_set_baud(uint32_t token, uint32_t baud)
{
    if (!s_dev_mutex || token == 0U || baud == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(s_dev_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    portENTER_CRITICAL(&s_stats_lock);
    bool valid = (s_owner == USB_SERIAL_OWNER_RCT && s_owner_token == token && !s_release_pending &&
                  s_owner_epoch == s_conn_epoch && s_connected);
    portEXIT_CRITICAL(&s_stats_lock);

    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (valid && s_cdc_dev != NULL) {
        err = line_apply(s_cdc_dev, s_active_drv, baud);
    }
    xSemaphoreGive(s_dev_mutex);
    return err;
}

void usb_serial_host_request_line_recovery(uint32_t token)
{
    if (token == 0U) {
        return;
    }

    TaskHandle_t dev_task = NULL;
    portENTER_CRITICAL(&s_stats_lock);
    if (s_owner == USB_SERIAL_OWNER_RCT && s_owner_token == token && s_owner_epoch == s_conn_epoch && s_connected) {
        s_connected = false;
        s_conn_epoch++;
        dev_task = s_usb_dev_task;
    }
    portEXIT_CRITICAL(&s_stats_lock);

    if (dev_task != NULL) {
        (void)xTaskNotify(dev_task, USB_NOTIFY_BIT_RELINE, eSetBits);
    }
}

esp_err_t usb_serial_host_write(uint32_t token, const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    if (!data || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_dev_mutex || token == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    bool valid = false;
    portENTER_CRITICAL(&s_stats_lock);
    if (s_owner != USB_SERIAL_OWNER_NONE && s_owner_token == token && !s_release_pending &&
        s_owner_epoch == s_conn_epoch && s_connected) {
        s_write_in_flight = true;
        valid = true;
    }
    portEXIT_CRITICAL(&s_stats_lock);

    if (!valid) {
        return ESP_ERR_INVALID_STATE;
    }

    if (xSemaphoreTake(s_dev_mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        portENTER_CRITICAL(&s_stats_lock);
        s_write_in_flight = false;
        if (s_release_pending) {
            s_release_pending = false;
            s_owner = USB_SERIAL_OWNER_NONE;
            s_owner_token = 0;
            s_owner_epoch = 0;
        }
        portEXIT_CRITICAL(&s_stats_lock);
        return ESP_ERR_TIMEOUT;
    }

    portENTER_CRITICAL(&s_stats_lock);
    bool still_valid = (s_owner != USB_SERIAL_OWNER_NONE && s_owner_token == token && !s_release_pending &&
                        s_owner_epoch == s_conn_epoch && s_connected);
    portEXIT_CRITICAL(&s_stats_lock);

    if (!still_valid || s_cdc_dev == NULL) {
        xSemaphoreGive(s_dev_mutex);
        portENTER_CRITICAL(&s_stats_lock);
        s_write_in_flight = false;
        if (s_release_pending) {
            s_release_pending = false;
            s_owner = USB_SERIAL_OWNER_NONE;
            s_owner_token = 0;
            s_owner_epoch = 0;
        }
        portEXIT_CRITICAL(&s_stats_lock);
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

    int64_t now_ms = esp_timer_get_time() / 1000LL;
    portENTER_CRITICAL(&s_stats_lock);
    if (offset > 0) {
        s_tx_bytes += offset;
        s_last_tx_ms = now_ms;
    }
    s_write_in_flight = false;
    if (s_release_pending) {
        s_release_pending = false;
        s_owner = USB_SERIAL_OWNER_NONE;
        s_owner_token = 0;
        s_owner_epoch = 0;
    }
    portEXIT_CRITICAL(&s_stats_lock);

    return err;
}

usb_serial_owner_t usb_serial_host_get_owner(void)
{
    portENTER_CRITICAL(&s_stats_lock);
    usb_serial_owner_t owner = s_owner;
    portEXIT_CRITICAL(&s_stats_lock);
    return owner;
}

bool usb_serial_host_txn_active(void) { return usb_serial_host_get_owner() == USB_SERIAL_OWNER_RCT; }

bool usb_serial_host_is_token_connected(uint32_t token)
{
    if (token == 0) {
        return false;
    }
    portENTER_CRITICAL(&s_stats_lock);
    bool ok = (s_owner != USB_SERIAL_OWNER_NONE && s_owner_token == token && !s_release_pending &&
               s_owner_epoch == s_conn_epoch && s_connected);
    portEXIT_CRITICAL(&s_stats_lock);
    return ok;
}

StreamBufferHandle_t usb_serial_host_get_rx_stream(void) { return s_rx_stream; }

size_t usb_serial_host_rct_read(uint32_t token, uint8_t *out, size_t max_len, uint32_t timeout_ms)
{
    if (!out || max_len == 0 || !s_rct_stream || token == 0) {
        return 0;
    }
    bool valid = false;
    portENTER_CRITICAL(&s_stats_lock);
    valid = (s_owner == USB_SERIAL_OWNER_RCT && s_owner_token == token && !s_release_pending &&
             s_owner_epoch == s_conn_epoch && s_connected);
    portEXIT_CRITICAL(&s_stats_lock);
    if (!valid) {
        return 0;
    }
    return xStreamBufferReceive(s_rct_stream, out, max_len, pdMS_TO_TICKS(timeout_ms));
}

void usb_serial_host_rct_flush(uint32_t token)
{
    if (!s_rct_stream || token == 0) {
        return;
    }
    bool valid = false;
    portENTER_CRITICAL(&s_stats_lock);
    valid = (s_owner == USB_SERIAL_OWNER_RCT && s_owner_token == token);
    portEXIT_CRITICAL(&s_stats_lock);
    if (!valid) {
        return;
    }
    uint8_t drain[128];
    while (xStreamBufferReceive(s_rct_stream, drain, sizeof(drain), 0) > 0) {
        /* discard */
    }
}

void usb_serial_host_get_timings(int64_t *last_rx_ms, int64_t *last_tx_ms, int64_t *open_ms)
{
    portENTER_CRITICAL(&s_stats_lock);
    if (last_rx_ms) {
        *last_rx_ms = s_last_rx_ms;
    }
    if (last_tx_ms) {
        *last_tx_ms = s_last_tx_ms;
    }
    if (open_ms) {
        *open_ms = s_open_ms;
    }
    portEXIT_CRITICAL(&s_stats_lock);
}

void usb_serial_host_get_status(usb_host_status_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));

    portENTER_CRITICAL(&s_stats_lock);
    out->attached = s_attached;
    out->connected = s_connected;
    out->vid = s_active_vid;
    out->pid = s_active_pid;
    out->baud_rate = s_baud_rate;
    out->data_bits = s_data_bits;
    out->parity = s_parity;
    out->stop_bits = s_stop_bits;
    out->rx_bytes = s_rx_bytes;
    out->tx_bytes = s_tx_bytes;
    out->rx_overflow_drops = s_rx_overflow_drops;
    out->unplug_count = s_unplug_count;
    portEXIT_CRITICAL(&s_stats_lock);
}

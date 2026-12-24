#include "ws_internal.h"

#include <inttypes.h>
#include <string.h>
#include "bridge_proto.h"
#include "dks_trigger_scan.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/stream_buffer.h"
#include "radio_txn.h"
#include "usb_serial_host.h"

static const char *TAG = "ws_session";

/* Server -> Serial PSRAM ring buffer (protected by s_rb_mutex) */
static uint8_t *s_tx_rb = NULL;
static size_t s_tx_rb_cap = 0;
static size_t s_tx_rb_head = 0;
static size_t s_tx_rb_tail = 0;
static size_t s_tx_rb_count = 0;

esp_err_t ws_session_init_ringbuf(void)
{
    s_tx_rb = (uint8_t *)heap_caps_malloc(BRIDGE_TX_RINGBUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_tx_rb) {
        ESP_LOGE(TAG, "PSRAM unavailable; failed to allocate %u KB Server->Serial ring buffer",
                 (unsigned)(BRIDGE_TX_RINGBUF_BYTES / 1024));
        return ESP_ERR_NO_MEM;
    }
    s_tx_rb_cap = BRIDGE_TX_RINGBUF_BYTES;
    ESP_LOGI(TAG, "Allocated %u KB Server->Serial ring buffer in PSRAM",
             (unsigned)(s_tx_rb_cap / 1024));
    return ESP_OK;
}

void tx_rb_clear(void)
{
    if (!s_rb_mutex) {
        return;
    }
    wdt_mutex_take(s_rb_mutex, "s_rb_mutex");
    s_tx_rb_head = 0;
    s_tx_rb_tail = 0;
    s_tx_rb_count = 0;
    xSemaphoreGive(s_rb_mutex);
}

size_t tx_rb_used(void)
{
    if (!s_rb_mutex) {
        return 0;
    }
    wdt_mutex_take(s_rb_mutex, "s_rb_mutex");
    size_t used = s_tx_rb_count;
    xSemaphoreGive(s_rb_mutex);
    return used;
}

size_t tx_rb_push(const uint8_t *data, size_t len)
{
    if (!s_tx_rb || !data || len == 0) {
        return 0;
    }

    wdt_mutex_take(s_rb_mutex, "s_rb_mutex");
    size_t free_space = s_tx_rb_cap - s_tx_rb_count;
    size_t to_write = len < free_space ? len : free_space;

    if (to_write > 0) {
        size_t first = s_tx_rb_cap - s_tx_rb_head;
        if (first > to_write) {
            first = to_write;
        }
        memcpy(s_tx_rb + s_tx_rb_head, data, first);
        size_t second = to_write - first;
        if (second > 0) {
            memcpy(s_tx_rb, data + first, second);
        }
        s_tx_rb_head = (s_tx_rb_head + to_write) % s_tx_rb_cap;
        s_tx_rb_count += to_write;
    }
    xSemaphoreGive(s_rb_mutex);

    if (to_write > 0 && s_writer_task != NULL) {
        (void)xTaskNotifyGive(s_writer_task);
    }
    return to_write;
}

size_t tx_rb_pop(uint8_t *dst, size_t max_len)
{
    if (!s_tx_rb || !dst || max_len == 0) {
        return 0;
    }

    wdt_mutex_take(s_rb_mutex, "s_rb_mutex");
    size_t to_read = s_tx_rb_count < max_len ? s_tx_rb_count : max_len;
    if (to_read > 0) {
        size_t first = s_tx_rb_cap - s_tx_rb_tail;
        if (first > to_read) {
            first = to_read;
        }
        memcpy(dst, s_tx_rb + s_tx_rb_tail, first);
        size_t second = to_read - first;
        if (second > 0) {
            memcpy(dst + first, s_tx_rb, second);
        }
        s_tx_rb_tail = (s_tx_rb_tail + to_read) % s_tx_rb_cap;
        s_tx_rb_count -= to_read;
    }
    xSemaphoreGive(s_rb_mutex);

    return to_read;
}

void handle_binary_chunk(const uint8_t *data, size_t len)
{
    if (!data || len == 0) {
        return;
    }

    wdt_mutex_take(s_state_mutex, "s_state_mutex");
    bool allow_rx = s_authenticated && s_session_open && !s_session_closing;
    xSemaphoreGive(s_state_mutex);

    if (!allow_rx) {
        report_data_loss(ERR_KIND_OVERFLOW, len);
        return;
    }

    if (usb_serial_host_txn_active()) {
        report_data_loss(ERR_KIND_SERIAL_UNAVAILABLE, len);
        return;
    }

    usb_host_status_t usb;
    usb_serial_host_get_status(&usb);
    if (!usb.connected) {
        report_data_loss(ERR_KIND_SERIAL_UNAVAILABLE, len);
        return;
    }

    size_t pushed = tx_rb_push(data, len);
    if (pushed > 0) {
        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        s_rx_bytes += pushed;
        xSemaphoreGive(s_state_mutex);
    }
    if (pushed < len) {
        report_data_loss(ERR_KIND_OVERFLOW, len - pushed);
    }
}

void ws_serial_writer_task(void *arg)
{
    (void)arg;
    uint8_t chunk[WS_SERIAL_WRITE_CHUNK];
    dks_trigger_scan_t at_scan;
    dks_trigger_reset(&at_scan);
    bool wdt_subscribed = (esp_task_wdt_add(NULL) == ESP_OK);

    while (true) {
        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }
        size_t n = tx_rb_pop(chunk, sizeof(chunk));

        usb_host_status_t usb_st;
        usb_serial_host_get_status(&usb_st);
        bool reset_matcher = false;
        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        if (s_at_matcher_reset) {
            s_at_matcher_reset = false;
            reset_matcher = true;
        }
        xSemaphoreGive(s_state_mutex);
        if (reset_matcher || !usb_st.connected) {
            dks_trigger_reset(&at_scan);
        }

        if (n == 0) {
            size_t rem_used = tx_rb_used();
            int64_t now_us = esp_timer_get_time();
            bool finalize_close = false;
            uint32_t close_id = 0;
            uint32_t release_tok = 0;
            bool should_credit = false;
            uint32_t credit_id = 0;
            uint32_t credit_written = 0;
            int64_t next_due_us = INT64_MAX;

            wdt_mutex_take(s_state_mutex, "s_state_mutex");
            if (s_session_closing && rem_used == 0) {
                s_session_open = false;
                s_session_closing = false;
                close_id = s_session_id;
                release_tok = s_session_token;
                s_session_token = 0;
                finalize_close = s_connected && s_authenticated;
                if (finalize_close && s_credit_pacer.pending) {
                    should_credit = true;
                    credit_id = s_credit_pacer.session_id;
                    credit_written = s_credit_pacer.last_written;
                }
                dks_credit_pacer_on_session_close(&s_credit_pacer);
                dks_close_drain_init(&s_close_drain);
            } else if (s_connected && s_authenticated && (s_session_open || s_session_closing)) {
                should_credit = dks_credit_pacer_poll(
                    &s_credit_pacer, rem_used, now_us, &credit_id, &credit_written, &next_due_us);
            }
            xSemaphoreGive(s_state_mutex);

            if (release_tok != 0) {
                usb_serial_host_release(release_tok);
            }
            if (finalize_close) {
                if (should_credit) {
                    send_final_credit_msg(credit_id, credit_written);
                } else {
                    ws_msg_drop_pending_credit();
                }
                send_session_ack(close_id, "closed");
                ESP_LOGI(TAG, "Session closed after draining TX buffer (id=%" PRIu32 ")", close_id);
                continue;
            }
            if (should_credit) {
                send_credit_msg(credit_id, credit_written);
            }

            TickType_t wait_ticks = pdMS_TO_TICKS(100);
            if (next_due_us != INT64_MAX) {
                int64_t rem_us = next_due_us - now_us;
                if (rem_us <= 0) {
                    continue;
                }
                uint32_t wait_ms = (uint32_t)((rem_us + 999LL) / 1000LL);
                if (wait_ms < 100U) {
                    wait_ticks = pdMS_TO_TICKS(wait_ms > 0U ? wait_ms : 1U);
                }
            }
            (void)ulTaskNotifyTake(pdTRUE, wait_ticks);
            continue;
        }

        if (usb_serial_host_txn_active()) {
            ESP_LOGW(TAG, "Serial write blocked by active serial transaction (%u bytes dropped)", (unsigned)n);
            report_data_loss(ERR_KIND_SERIAL_UNAVAILABLE, n);
            continue;
        }

        int64_t now_us = esp_timer_get_time();
        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        bool drop_before = dks_close_drain_should_drop(&s_close_drain, now_us, false);
        xSemaphoreGive(s_state_mutex);

        if (drop_before) {
            size_t rest = tx_rb_used();
            tx_rb_clear();
            report_data_loss(ERR_KIND_SERIAL_WRITE_TIMEOUT, (uint64_t)n + (uint64_t)rest);

            wdt_mutex_take(s_state_mutex, "s_state_mutex");
            s_session_open = false;
            s_session_closing = false;
            uint32_t close_id = s_session_id;
            uint32_t release_tok = s_session_token;
            s_session_token = 0;
            dks_credit_pacer_on_session_close(&s_credit_pacer);
            dks_close_drain_init(&s_close_drain);
            bool can_ack = s_connected && s_authenticated;
            xSemaphoreGive(s_state_mutex);

            radio_txn_note_cut_session();
            if (release_tok != 0) {
                usb_serial_host_release(release_tok);
            }

            if (can_ack) {
                ws_msg_drop_pending_credit();
                send_session_ack(close_id, "closed");
            }
            ESP_LOGW(TAG, "Session close drain expired; dropped %u bytes (id=%" PRIu32 ")",
                     (unsigned)(n + rest), close_id);
            continue;
        }

        /* Scan every attempted chunk for +++\r\n (F2.10 / D-10 / F5.4) */
        if (dks_trigger_feed(&at_scan, chunk, n)) {
            ESP_LOGW(TAG, "Detected +++\\r\\n sequence forwarded to USB stick; reporting radio_command_mode");
            radio_txn_set_unknown();
            report_data_loss(ERR_KIND_RADIO_COMMAND_MODE, 0);
        }

        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        uint32_t write_tok = s_session_token;
        xSemaphoreGive(s_state_mutex);

        esp_err_t err = usb_serial_host_write(write_tok, chunk, n, WS_SERIAL_WRITE_TIMEOUT_MS);
        now_us = esp_timer_get_time();

        if (err == ESP_ERR_TIMEOUT) {
            ESP_LOGW(TAG, "Serial write timeout (%u bytes dropped)", (unsigned)n);
            wdt_mutex_take(s_state_mutex, "s_state_mutex");
            bool drop_rest = dks_close_drain_should_drop(&s_close_drain, now_us, true);
            xSemaphoreGive(s_state_mutex);
            if (drop_rest) {
                size_t rest = tx_rb_used();
                tx_rb_clear();
                report_data_loss(ERR_KIND_SERIAL_WRITE_TIMEOUT, (uint64_t)n + (uint64_t)rest);
                wdt_mutex_take(s_state_mutex, "s_state_mutex");
                s_session_open = false;
                s_session_closing = false;
                uint32_t close_id = s_session_id;
                uint32_t release_tok = s_session_token;
                s_session_token = 0;
                dks_credit_pacer_on_session_close(&s_credit_pacer);
                dks_close_drain_init(&s_close_drain);
                bool can_ack = s_connected && s_authenticated;
                xSemaphoreGive(s_state_mutex);
                radio_txn_note_cut_session();
                if (release_tok != 0) {
                    usb_serial_host_release(release_tok);
                }
                if (can_ack) {
                    ws_msg_drop_pending_credit();
                    send_session_ack(close_id, "closed");
                }
            } else {
                radio_txn_note_cut_session();
                report_data_loss(ERR_KIND_SERIAL_WRITE_TIMEOUT, n);
            }
        } else if (err != ESP_OK) {
            dks_trigger_reset(&at_scan);
            ESP_LOGW(TAG, "Serial write failed (%s; %u bytes dropped)", esp_err_to_name(err), (unsigned)n);
            report_data_loss(ERR_KIND_SERIAL_UNAVAILABLE, n);
        } else {
            size_t remaining = tx_rb_used();
            bool should_credit = false;
            uint32_t credit_id = 0;
            uint32_t written = 0;

            wdt_mutex_take(s_state_mutex, "s_state_mutex");
            s_session_written += (uint32_t)n;
            if (s_connected && s_authenticated && (s_session_open || s_session_closing)) {
                dks_credit_pacer_on_write(&s_credit_pacer, s_session_id, s_session_written, remaining, now_us);
                should_credit = dks_credit_pacer_poll(
                    &s_credit_pacer, remaining, now_us, &credit_id, &written, NULL);
            }
            xSemaphoreGive(s_state_mutex);

            if (should_credit) {
                send_credit_msg(credit_id, written);
            }
        }
    }
}

static void drain_usb_rx_stream(StreamBufferHandle_t stream)
{
    uint8_t discard[128];
    while (xStreamBufferReceive(stream, discard, sizeof(discard), 0) > 0) {
        /* discard */
    }
}

void ws_serial_reader_task(void *arg)
{
    (void)arg;
    uint8_t buf[BRIDGE_MAX_TX_FRAME_BYTES];
    uint32_t seen_flush_gen = 0;
    bool wdt_subscribed = (esp_task_wdt_add(NULL) == ESP_OK);

    while (true) {
        if (wdt_subscribed) {
            (void)esp_task_wdt_reset();
        }
        StreamBufferHandle_t stream = usb_serial_host_get_rx_stream();
        if (!stream) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        bool flush_req = (s_rx_flush_gen != seen_flush_gen);
        if (flush_req) {
            seen_flush_gen = s_rx_flush_gen;
        }
        xSemaphoreGive(s_state_mutex);

        if (flush_req) {
            drain_usb_rx_stream(stream);
            if (s_flush_rx_done_sem != NULL) {
                xSemaphoreGive(s_flush_rx_done_sem);
            }
            continue;
        }

        /* Block until RX data arrives (wakes immediately) or the idle timeout elapses. Idle and
         * active paths share this receive: when no session is active the bytes are discarded by the
         * post-receive state re-check below, which also keeps data that raced a session open. */
        size_t total = xStreamBufferReceive(stream, buf, sizeof(buf), pdMS_TO_TICKS(5000));
        if (total == 0) {
            continue;
        }

        wdt_mutex_take(s_state_mutex, "s_state_mutex");
        bool flushed_mid_read = (s_rx_flush_gen != seen_flush_gen);
        if (flushed_mid_read) {
            seen_flush_gen = s_rx_flush_gen;
        }
        bool active = s_connected && s_authenticated && s_session_open && !s_session_closing;
        xSemaphoreGive(s_state_mutex);

        if (flushed_mid_read) {
            drain_usb_rx_stream(stream);
            if (s_flush_rx_done_sem != NULL) {
                xSemaphoreGive(s_flush_rx_done_sem);
            }
            continue;
        }
        if (!active) {
            continue;
        }

        int64_t deadline_us = esp_timer_get_time() + (int64_t)BRIDGE_SERIAL_FLUSH_MS * 1000LL;
        while (total < BRIDGE_MAX_TX_FRAME_BYTES) {
            int64_t rem_us = deadline_us - esp_timer_get_time();
            if (rem_us <= 0) {
                break;
            }
            uint32_t wait_ms = (uint32_t)((rem_us + 999) / 1000);
            size_t more = xStreamBufferReceive(
                stream, buf + total, BRIDGE_MAX_TX_FRAME_BYTES - total, pdMS_TO_TICKS(wait_ms));
            if (more == 0) {
                break;
            }
            total += more;
        }

        if (ws_send_bin_locked(buf, total)) {
            wdt_mutex_take(s_state_mutex, "s_state_mutex");
            s_tx_bytes += total;
            xSemaphoreGive(s_state_mutex);
        } else {
            report_data_loss(ERR_KIND_OVERFLOW, total);
        }
    }
}

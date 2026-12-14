#include "radio_txn.h"

#include <string.h>
#include "dks_at_profile.h"
#include "esp_attr.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "ota_mgr.h"
#include "restart_gate.h"
#include "usb_serial_host.h"

static RTC_NOINIT_ATTR dks_radio_rtc_record_t s_radio_rtc;
static portMUX_TYPE s_radio_lock = portMUX_INITIALIZER_UNLOCKED;

static dks_radio_state_t s_radio_state = DKS_RADIO_OK;
static bool s_update_mode_marked = false;
static bool s_has_cut_session = false;
static int64_t s_last_cut_session_ms = 0;

typedef struct {
    uint32_t token;
    bool acquired;
    bool was_acquired;
    bool wdt_subscribed;
} rct_io_ctx_t;

static void feed_wdt_if_subscribed(rct_io_ctx_t *ctx)
{
    if (ctx != NULL && ctx->wdt_subscribed) {
        (void)esp_task_wdt_reset();
    }
}

static uint64_t rct_now_ms(void *ctx)
{
    (void)ctx;
    int64_t ms = esp_timer_get_time() / 1000LL;
    return (ms > 0) ? (uint64_t)ms : 0ULL;
}

static bool rct_is_disconnected(void *ctx)
{
    rct_io_ctx_t *c = (rct_io_ctx_t *)ctx;
    if (c != NULL && c->acquired && c->token != 0) {
        return !usb_serial_host_is_token_connected(c->token);
    }
    usb_host_status_t st;
    usb_serial_host_get_status(&st);
    return !st.connected;
}

static int rct_write(void *ctx, const uint8_t *buf, size_t len)
{
    rct_io_ctx_t *c = (rct_io_ctx_t *)ctx;
    if (!c || !c->acquired || c->token == 0) {
        return -1;
    }
    feed_wdt_if_subscribed(c);
    esp_err_t err = usb_serial_host_write(c->token, buf, len, 1000);
    feed_wdt_if_subscribed(c);
    if (err != ESP_OK) {
        return -1;
    }
    return (int)len;
}

static int rct_read_bytes(void *ctx, uint8_t *buf, size_t max_len, uint32_t timeout_ms)
{
    rct_io_ctx_t *c = (rct_io_ctx_t *)ctx;
    if (!c || !c->acquired || c->token == 0 || !buf || max_len == 0) {
        return 0;
    }

    uint64_t start = rct_now_ms(ctx);
    while (true) {
        feed_wdt_if_subscribed(c);
        if (rct_is_disconnected(ctx)) {
            return 0;
        }
        uint64_t now = rct_now_ms(ctx);
        uint64_t elapsed = (now >= start) ? (now - start) : 0ULL;
        if (elapsed >= timeout_ms) {
            return 0;
        }
        uint32_t rem = (uint32_t)(timeout_ms - elapsed);
        uint32_t slice = (rem > 500U) ? 500U : rem;
        size_t n = usb_serial_host_rct_read(c->token, buf, max_len, slice);
        if (n > 0) {
            return (int)n;
        }
        if (timeout_ms == 0U) {
            return 0;
        }
    }
}

static bool rct_acquire(void *ctx, bool *session_holds_out)
{
    rct_io_ctx_t *c = (rct_io_ctx_t *)ctx;
    if (!c) {
        return false;
    }

    uint32_t tok = 0;
    if (usb_serial_host_acquire(USB_SERIAL_OWNER_RCT, &tok) == ESP_OK && tok != 0) {
        c->token = tok;
        c->acquired = true;
        c->was_acquired = true;
        usb_serial_host_rct_flush(tok);

        portENTER_CRITICAL(&s_radio_lock);
        dks_radio_rtc_encode(&s_radio_rtc, s_radio_state, true, s_update_mode_marked);
        portEXIT_CRITICAL(&s_radio_lock);
        return true;
    }

    if (session_holds_out != NULL) {
        *session_holds_out = (usb_serial_host_get_owner() == USB_SERIAL_OWNER_SESSION);
    }
    return false;
}

static void rct_release(void *ctx)
{
    rct_io_ctx_t *c = (rct_io_ctx_t *)ctx;
    if (c != NULL && c->acquired && c->token != 0) {
        usb_serial_host_release(c->token);
        c->acquired = false;
        c->token = 0;
    }
}

void radio_txn_init(void)
{
    bool is_por = (esp_reset_reason() == ESP_RST_POWERON);
    dks_radio_state_t st = DKS_RADIO_OK;
    bool upd = false;

    portENTER_CRITICAL(&s_radio_lock);
    (void)dks_radio_rtc_decode(&s_radio_rtc, is_por, &st, &upd);
    s_radio_state = st;
    s_update_mode_marked = upd;
    dks_radio_rtc_encode(&s_radio_rtc, s_radio_state, false, s_update_mode_marked);
    portEXIT_CRITICAL(&s_radio_lock);
}

void radio_txn_clear_rtc(void)
{
    portENTER_CRITICAL(&s_radio_lock);
    s_radio_state = DKS_RADIO_OK;
    s_update_mode_marked = false;
    s_has_cut_session = false;
    s_last_cut_session_ms = 0;
    dks_radio_rtc_clear(&s_radio_rtc);
    portEXIT_CRITICAL(&s_radio_lock);
}

dks_rct_err_t radio_txn_run(
    const char *const *cmds,
    size_t count,
    bool console_mode,
    dks_at_txn_result_t *out)
{
    if (out == NULL) {
        return DKS_RCT_ERR_INVALID_ARG;
    }
    if (dks_restart_gate_is_pending() || ota_mgr_is_active()) {
        memset(out, 0, sizeof(*out));
        out->err = DKS_RCT_ERR_BUSY;
        out->radio_state = radio_txn_get_state();
        out->update_mode_marked = radio_txn_is_update_mode();
        return DKS_RCT_ERR_BUSY;
    }

    rct_io_ctx_t ctx = {
        .token = 0,
        .acquired = false,
        .was_acquired = false,
        .wdt_subscribed = (esp_task_wdt_status(NULL) == ESP_OK),
    };

    bool session_holds = false;
    if (!rct_acquire(&ctx, &session_holds)) {
        memset(out, 0, sizeof(*out));
        out->err = session_holds ? DKS_RCT_ERR_SESSION_OPEN : DKS_RCT_ERR_BUSY;
        out->radio_state = radio_txn_get_state();
        out->update_mode_marked = radio_txn_is_update_mode();
        return out->err;
    }

    int64_t last_rx_ms = 0;
    int64_t last_tx_ms = 0;
    int64_t open_ms = 0;
    usb_serial_host_get_timings(&last_rx_ms, &last_tx_ms, &open_ms);

    portENTER_CRITICAL(&s_radio_lock);
    bool upd = s_update_mode_marked;
    bool has_cut = s_has_cut_session;
    int64_t cut_ms = s_last_cut_session_ms;
    portEXIT_CRITICAL(&s_radio_lock);

    dks_at_txn_precheck_t pre = {
        .last_rx_ms = (last_rx_ms > 0) ? (uint64_t)last_rx_ms : 0ULL,
        .last_tx_ms = (last_tx_ms > 0) ? (uint64_t)last_tx_ms : 0ULL,
        .open_ms = (open_ms > 0) ? (uint64_t)open_ms : 0ULL,
        .has_cut_session = has_cut,
        .cut_session_ms = (cut_ms > 0) ? (uint64_t)cut_ms : 0ULL,
        .update_mode_marked = upd,
        .console_mode = console_mode,
    };

    const dks_at_txn_io_t io = {
        .write = rct_write,
        .read_bytes = rct_read_bytes,
        .now_ms = rct_now_ms,
        .is_disconnected = rct_is_disconnected,
        .acquire_rct = NULL,
        .release_rct = rct_release,
        .ctx = &ctx,
    };

    dks_rct_err_t err = dks_at_txn_run(&io, dks_at_profile_default(), &pre, cmds, count, out);

    /* Defensive release on every exit path */
    rct_release(&ctx);

    portENTER_CRITICAL(&s_radio_lock);
    if (out->update_mode_marked) {
        s_update_mode_marked = true;
        s_radio_state = DKS_RADIO_UNKNOWN;
    } else if (ctx.was_acquired) {
        s_radio_state = out->radio_state;
    }
    dks_radio_rtc_encode(&s_radio_rtc, s_radio_state, false, s_update_mode_marked);
    portEXIT_CRITICAL(&s_radio_lock);

    return err;
}

dks_radio_state_t radio_txn_get_state(void)
{
    portENTER_CRITICAL(&s_radio_lock);
    dks_radio_state_t st = s_radio_state;
    portEXIT_CRITICAL(&s_radio_lock);
    return st;
}

const char *radio_txn_get_state_str(void)
{
    if (usb_serial_host_get_owner() == USB_SERIAL_OWNER_RCT) {
        return "busy";
    }
    return dks_radio_state_str(radio_txn_get_state());
}

bool radio_txn_is_update_mode(void)
{
    portENTER_CRITICAL(&s_radio_lock);
    bool upd = s_update_mode_marked;
    portEXIT_CRITICAL(&s_radio_lock);
    return upd;
}

void radio_txn_set_unknown(void)
{
    portENTER_CRITICAL(&s_radio_lock);
    s_radio_state = DKS_RADIO_UNKNOWN;
    dks_radio_rtc_encode(&s_radio_rtc, s_radio_state, false, s_update_mode_marked);
    portEXIT_CRITICAL(&s_radio_lock);
}

void radio_txn_note_cut_session(void)
{
    int64_t now_ms = esp_timer_get_time() / 1000LL;
    portENTER_CRITICAL(&s_radio_lock);
    s_has_cut_session = true;
    s_last_cut_session_ms = now_ms;
    portEXIT_CRITICAL(&s_radio_lock);
}

void radio_txn_on_usb_disconnect(void)
{
    portENTER_CRITICAL(&s_radio_lock);
    s_update_mode_marked = false;
    s_radio_state = DKS_RADIO_OK;
    dks_radio_rtc_encode(&s_radio_rtc, s_radio_state, false, false);
    portEXIT_CRITICAL(&s_radio_lock);
}

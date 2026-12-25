#include "radio_txn.h"

#include <stdio.h>
#include <string.h>
#include "dks_at_profile.h"
#include "dks_cfg_validate.h"
#include "dks_e220.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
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
    const rct_io_ctx_t *c = (const rct_io_ctx_t *)ctx;
    return !usb_serial_host_is_token_connected(c->token);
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

dks_rct_err_t radio_txn_run(const char *const *cmds, size_t count, bool console_mode, dks_at_txn_result_t *out)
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
    bool acquired = rct_acquire(&ctx, &session_holds);
    usb_host_status_t usb;
    usb_serial_host_get_status(&usb);
    /* No stick: fall through so dks_at_txn_run reports profile/serial_unavailable in contract order.
     * rct_write refuses an unacquired ctx, so nothing can be sent. */
    if (!acquired && (session_holds || usb.connected)) {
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

#define E220_CFG_BAUD 9600U

static void e220_set_err(char *err_out, size_t cap, const char *code)
{
    if (err_out != NULL && cap > 0U) {
        snprintf(err_out, cap, "%s", code);
    }
}

/* Collects up to `want` bytes; returns bytes collected (fewer on timeout/disconnect). */
static size_t e220_collect(rct_io_ctx_t *ctx, uint8_t *buf, size_t want, uint32_t timeout_ms)
{
    uint64_t start = rct_now_ms(ctx);
    size_t got = 0;
    while (got < want) {
        uint64_t now = rct_now_ms(ctx);
        uint64_t elapsed = (now >= start) ? (now - start) : 0ULL;
        if (elapsed >= timeout_ms) {
            break;
        }
        int n = rct_read_bytes(ctx, buf + got, want - got, (uint32_t)(timeout_ms - elapsed));
        if (n <= 0) {
            break;
        }
        got += (size_t)n;
    }
    return got;
}

/* Sends an ASCII query and stores the printable, trimmed reply in dst (best effort). */
static void e220_query_text(rct_io_ctx_t *ctx, const char *cmd, size_t expect, uint32_t timeout_ms, char *dst,
                            size_t dst_cap)
{
    uint8_t buf[DKS_E220_STR_MAX];
    dst[0] = '\0';
    if (expect > sizeof(buf)) {
        expect = sizeof(buf);
    }
    usb_serial_host_rct_flush(ctx->token);
    if (rct_write(ctx, (const uint8_t *)cmd, strlen(cmd)) < 0) {
        return;
    }
    size_t n = e220_collect(ctx, buf, expect, timeout_ms);
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1U < dst_cap; i++) {
        if (buf[i] >= 0x20U && buf[i] <= 0x7EU) {
            dst[o++] = (char)buf[i];
        }
    }
    while (o > 0 && dst[o - 1U] == ' ') {
        o--;
    }
    dst[o] = '\0';
}

static esp_err_t e220_do_read(rct_io_ctx_t *ctx, dks_e220_cfg_t *cfg, bool ident, const char **err)
{
    static const uint8_t req[DKS_E220_READ_REQ_LEN] = {0xC1, 0x00, 0x0B};
    uint8_t rep[DKS_E220_READ_REPLY_LEN];

    usb_serial_host_rct_flush(ctx->token);
    if (rct_write(ctx, req, sizeof(req)) < 0) {
        *err = "usb_disconnected";
        return ESP_FAIL;
    }
    size_t n = e220_collect(ctx, rep, sizeof(rep), 1000);
    if (n == 0) {
        *err = rct_is_disconnected(ctx) ? "usb_disconnected" : "e220_no_reply";
        return ESP_ERR_TIMEOUT;
    }
    if (n < sizeof(rep) || !dks_e220_decode_read_reply(rep, cfg)) {
        *err = "e220_bad_reply";
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (ident) {
        /* DSD.cs sends AT+FWCODE=? and AT+DEVTYPE=? without CRLF and sleeps ~80 ms between queries. */
        vTaskDelay(pdMS_TO_TICKS(80));
        e220_query_text(ctx, "AT+FWCODE=?", 17, 300, cfg->fw_code, sizeof(cfg->fw_code));
        vTaskDelay(pdMS_TO_TICKS(80));
        e220_query_text(ctx, "AT+DEVTYPE=?", 23, 400, cfg->dev_type, sizeof(cfg->dev_type));
    }
    return ESP_OK;
}

typedef esp_err_t (*e220_body_fn)(rct_io_ctx_t *ctx, void *arg, const char **err);

/* Common wrapper: acquire RCT, 9600 8N1, run body, ALWAYS restore 19200 8N1 + release. */
static esp_err_t e220_run(e220_body_fn body, void *arg, char *err_out, size_t err_cap)
{
    e220_set_err(err_out, err_cap, "");
    if (dks_restart_gate_is_pending() || ota_mgr_is_active()) {
        e220_set_err(err_out, err_cap, "restart_pending");
        return ESP_ERR_INVALID_STATE;
    }
    if (radio_txn_is_update_mode()) {
        e220_set_err(err_out, err_cap, "radio_update_mode");
        return ESP_ERR_INVALID_STATE;
    }

    rct_io_ctx_t ctx = {
        .token = 0,
        .acquired = false,
        .was_acquired = false,
        .wdt_subscribed = (esp_task_wdt_status(NULL) == ESP_OK),
    };
    bool session_holds = false;
    if (!rct_acquire(&ctx, &session_holds)) {
        usb_host_status_t st;
        usb_serial_host_get_status(&st);
        const char *reason = "busy";
        if (session_holds) {
            reason = "session_open";
        } else if (!st.attached) {
            reason = "usb_disconnected";
        } else if (!st.connected) {
            reason = "serial_unavailable";
        }
        e220_set_err(err_out, err_cap, reason);
        return ESP_ERR_INVALID_STATE;
    }

    const char *err = "internal_error";
    esp_err_t res = usb_serial_host_set_baud(ctx.token, E220_CFG_BAUD);
    if (res != ESP_OK) {
        err = "serial_unavailable";
    } else {
        usb_serial_host_rct_flush(ctx.token);
        res = body(&ctx, arg, &err);
    }

    /* Unconditional restore of the DoorKing line coding (19200 8N1) before releasing. */
    bool restored = false;
    for (int attempt = 0; attempt < 3; attempt++) {
        feed_wdt_if_subscribed(&ctx);
        if (attempt > 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (usb_serial_host_set_baud(ctx.token, DKS_FIXED_BAUD_RATE) == ESP_OK) {
            restored = true;
            break;
        }
    }
    if (!restored) {
        ESP_LOGE("radio_txn", "failed to restore %u baud after E220 op; requesting line recovery",
                 (unsigned)DKS_FIXED_BAUD_RATE);
        usb_serial_host_request_line_recovery(ctx.token);
        if (res == ESP_OK) {
            res = ESP_FAIL;
            err = "serial_unavailable";
        }
    }
    usb_serial_host_rct_flush(ctx.token);
    rct_release(&ctx);

    portENTER_CRITICAL(&s_radio_lock);
    dks_radio_rtc_encode(&s_radio_rtc, s_radio_state, false, s_update_mode_marked);
    portEXIT_CRITICAL(&s_radio_lock);

    if (res != ESP_OK) {
        e220_set_err(err_out, err_cap, err);
    }
    return res;
}

static esp_err_t e220_read_body(rct_io_ctx_t *ctx, void *arg, const char **err)
{
    return e220_do_read(ctx, (dks_e220_cfg_t *)arg, true, err);
}

esp_err_t radio_txn_e220_read(dks_e220_cfg_t *out, char *err_out, size_t err_cap)
{
    if (out == NULL) {
        e220_set_err(err_out, err_cap, "internal_error");
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    return e220_run(e220_read_body, out, err_out, err_cap);
}

typedef struct {
    const dks_e220_cfg_t *in;
    bool preserve_key;
    dks_e220_cfg_t *out;
} e220_write_arg_t;

static esp_err_t e220_write_body(rct_io_ctx_t *ctx, void *varg, const char **err)
{
    e220_write_arg_t *a = (e220_write_arg_t *)varg;
    dks_e220_cfg_t want = *a->in;

    if (a->preserve_key) {
        dks_e220_cfg_t cur;
        esp_err_t r = e220_do_read(ctx, &cur, false, err);
        if (r != ESP_OK) {
            return r;
        }
        want.key = cur.key;
        mbedtls_platform_zeroize(&cur, sizeof(cur));
    }

    uint8_t req[DKS_E220_WRITE_REQ_LEN];
    uint8_t rep[DKS_E220_WRITE_REPLY_LEN];
    dks_e220_encode_write_req(&want, req);
    usb_serial_host_rct_flush(ctx->token);
    int w = rct_write(ctx, req, sizeof(req));
    mbedtls_platform_zeroize(req, sizeof(req));
    if (w < 0) {
        mbedtls_platform_zeroize(&want, sizeof(want));
        *err = "usb_disconnected";
        return ESP_FAIL;
    }
    size_t n = e220_collect(ctx, rep, sizeof(rep), 1000);
    if (n == 0) {
        mbedtls_platform_zeroize(&want, sizeof(want));
        *err = rct_is_disconnected(ctx) ? "usb_disconnected" : "e220_no_reply";
        return ESP_ERR_TIMEOUT;
    }
    if (n < sizeof(rep) || !dks_e220_validate_write_reply(rep)) {
        mbedtls_platform_zeroize(&want, sizeof(want));
        *err = "e220_bad_reply";
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* The module needs time to settle after a permanent write. */
    dks_e220_cfg_t rb;
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_err_t r = e220_do_read(ctx, &rb, true, err);
    if (r == ESP_OK) {
        if (dks_e220_cfg_matches_written(&want, &rb)) {
            *a->out = rb;
        } else {
            *err = "e220_readback_failed";
            r = ESP_ERR_INVALID_RESPONSE;
        }
    } else {
        *err = "e220_readback_failed";
    }
    mbedtls_platform_zeroize(&rb, sizeof(rb));
    mbedtls_platform_zeroize(&want, sizeof(want));
    return r;
}

esp_err_t radio_txn_e220_write(const dks_e220_cfg_t *in, bool preserve_key, dks_e220_cfg_t *out, char *err_out,
                               size_t err_cap)
{
    if (in == NULL || out == NULL) {
        e220_set_err(err_out, err_cap, "internal_error");
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    e220_write_arg_t arg = {.in = in, .preserve_key = preserve_key, .out = out};
    return e220_run(e220_write_body, &arg, err_out, err_cap);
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

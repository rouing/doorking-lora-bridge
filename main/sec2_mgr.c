#include "sec2_mgr.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "sdkconfig.h"
#include "config_store.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "protocomm.h"
#include "protocomm_security2.h"
#include "prov_mgr.h"
#include "session.pb-c.h"
#include "mbedtls/platform_util.h"

static const char *TAG = "sec2_mgr";

#define SEC2_PROV_EP_NAME    "dks-prov"
#define SEC2_SESSION_EP_NAME "protocomm-session"
#define SEC2_MAX_REQ_JSON    4096U
#define SEC2_RESP_BUF_SIZE   1024U

static SemaphoreHandle_t s_mutex = NULL;
static dks_sec2_mgr_t s_mgr;
static protocomm_t *s_pc[DKS_SEC2_TRANSPORT_COUNT] = { NULL, NULL };
static bool s_has_open_sid[DKS_SEC2_TRANSPORT_COUNT] = { false, false };
static uint32_t s_open_sid[DKS_SEC2_TRANSPORT_COUNT] = { 0, 0 };
/* A protocomm request is in flight with s_mutex released (3072-bit SRP math is slow). */
static bool s_req_busy[DKS_SEC2_TRANSPORT_COUNT] = { false, false };
static bool s_close_deferred[DKS_SEC2_TRANSPORT_COUNT] = { false, false };
static bool s_logout_req[DKS_SEC2_TRANSPORT_COUNT] = { false, false };

static uint8_t s_param_salt[DKS_SEC2_TRANSPORT_COUNT][DKS_SEC2_SALT_LEN];
static uint8_t s_param_verifier[DKS_SEC2_TRANSPORT_COUNT][DKS_SEC2_VERIFIER_LEN];
static protocomm_security2_params_t s_sec2_params[DKS_SEC2_TRANSPORT_COUNT];
static dks_sec2_transport_t s_transport_tags[DKS_SEC2_TRANSPORT_COUNT] = {
    [DKS_SEC2_TRANSPORT_LAN] = DKS_SEC2_TRANSPORT_LAN,
    [DKS_SEC2_TRANSPORT_BLE] = DKS_SEC2_TRANSPORT_BLE,
};

static uint64_t get_uptime_s(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000000ULL);
}

static bool transport_enabled(dks_sec2_transport_t t)
{
    if (t == DKS_SEC2_TRANSPORT_LAN) {
        return true;
    }
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    if (t == DKS_SEC2_TRANSPORT_BLE) {
        return true;
    }
#endif
    return false;
}

static void close_protocomm_locked(dks_sec2_transport_t t)
{
    if (s_req_busy[t]) {
        /* Never free a session while protocomm_req_handle() is using it. */
        s_close_deferred[t] = true;
        return;
    }
    if (s_pc[t] && s_has_open_sid[t]) {
        (void)protocomm_close_session(s_pc[t], s_open_sid[t]);
        s_has_open_sid[t] = false;
        s_open_sid[t] = 0;
    }
}

static void sync_params_locked(dks_sec2_transport_t t)
{
    const dks_sec2_cred_slot_t *cred = dks_sec2_get_active_cred(&s_mgr, t);
    if (cred && cred->source != DKS_SEC2_CRED_NONE) {
        memcpy(s_param_salt[t], cred->salt, DKS_SEC2_SALT_LEN);
        memcpy(s_param_verifier[t], cred->verifier, DKS_SEC2_VERIFIER_LEN);
    } else {
        mbedtls_platform_zeroize(s_param_salt[t], DKS_SEC2_SALT_LEN);
        mbedtls_platform_zeroize(s_param_verifier[t], DKS_SEC2_VERIFIER_LEN);
    }
    s_sec2_params[t].salt = (const char *)s_param_salt[t];
    s_sec2_params[t].salt_len = DKS_SEC2_SALT_LEN;
    s_sec2_params[t].verifier = (const char *)s_param_verifier[t];
    s_sec2_params[t].verifier_len = DKS_SEC2_VERIFIER_LEN;
}

static esp_err_t dks_prov_ep_handler(
    uint32_t session_id,
    const uint8_t *inbuf,
    ssize_t inlen,
    uint8_t **outbuf,
    ssize_t *outlen,
    void *priv_data)
{
    (void)session_id;
    dks_sec2_transport_t t = *(const dks_sec2_transport_t *)priv_data;
    prov_carrier_t carrier = (t == DKS_SEC2_TRANSPORT_BLE)
                                 ? PROV_CARRIER_BLE_SEC2
                                 : PROV_CARRIER_LAN_SEC2;

    if (!inbuf || inlen <= 0 || (size_t)inlen > SEC2_MAX_REQ_JSON || !outbuf || !outlen) {
        return ESP_ERR_INVALID_ARG;
    }

    char *req_str = (char *)malloc((size_t)inlen + 1U);
    if (!req_str) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(req_str, inbuf, (size_t)inlen);
    req_str[inlen] = '\0';

    char resp_buf[SEC2_RESP_BUF_SIZE];
    esp_err_t err = prov_mgr_handle_json(carrier, req_str, resp_buf, sizeof(resp_buf));
    mbedtls_platform_zeroize(req_str, (size_t)inlen + 1U);
    free(req_str);
    if (err != ESP_OK) {
        mbedtls_platform_zeroize(resp_buf, sizeof(resp_buf));
        return err;
    }

    size_t rlen = strlen(resp_buf);
    uint8_t *resp_alloc = (uint8_t *)malloc(rlen);
    if (!resp_alloc) {
        mbedtls_platform_zeroize(resp_buf, sizeof(resp_buf));
        return ESP_ERR_NO_MEM;
    }
    /* NOLINTNEXTLINE(bugprone-not-null-terminated-result) -- length-delimited protocomm response via *outlen */
    memcpy(resp_alloc, resp_buf, rlen);
    mbedtls_platform_zeroize(resp_buf, sizeof(resp_buf));
    *outbuf = resp_alloc;
    *outlen = (ssize_t)rlen;
    return ESP_OK;
}

static esp_err_t init_transport_protocomm(dks_sec2_transport_t t)
{
    if (!transport_enabled(t)) {
        return ESP_OK;
    }

    s_pc[t] = protocomm_new();
    if (!s_pc[t]) {
        return ESP_ERR_NO_MEM;
    }

    sync_params_locked(t);
    esp_err_t err = protocomm_set_security(s_pc[t], SEC2_SESSION_EP_NAME,
                                           &protocomm_security2, &s_sec2_params[t]);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "protocomm_set_security(%d) failed: %s", (int)t, esp_err_to_name(err));
        protocomm_delete(s_pc[t]);
        s_pc[t] = NULL;
        return err;
    }

    err = protocomm_add_endpoint(s_pc[t], SEC2_PROV_EP_NAME,
                                 dks_prov_ep_handler, &s_transport_tags[t]);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "protocomm_add_endpoint(%d) failed: %s", (int)t, esp_err_to_name(err));
        protocomm_delete(s_pc[t]);
        s_pc[t] = NULL;
        return err;
    }

    return ESP_OK;
}

esp_err_t sec2_mgr_init(void)
{
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
        if (!s_mutex) {
            return ESP_ERR_NO_MEM;
        }
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    dks_sec2_mgr_init(&s_mgr);

    char username[DKS_SEC2_USERNAME_MAX] = {0};
    uint8_t salt[DKS_SEC2_SALT_LEN] = {0};
    uint8_t verifier[DKS_SEC2_VERIFIER_LEN] = {0};
    uint32_t gen = 0;
    if (config_store_get_local_user(username, sizeof(username), salt, verifier, &gen)) {
        (void)dks_sec2_set_break_glass_user(&s_mgr, username, salt, verifier, gen);
    }

    esp_err_t err = init_transport_protocomm(DKS_SEC2_TRANSPORT_LAN);
    if (err == ESP_OK) {
        err = init_transport_protocomm(DKS_SEC2_TRANSPORT_BLE);
    }
    xSemaphoreGive(s_mutex);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Security 2 manager initialized (gen=%" PRIu32 ")", gen);
    }
    return err;
}

bool sec2_mgr_set_grant(
    const char *grant_id,
    const uint8_t salt[DKS_SEC2_SALT_LEN],
    const uint8_t verifier[DKS_SEC2_VERIFIER_LEN],
    uint64_t expires_uptime_s)
{
    if (!s_mutex) {
        return false;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool ok = dks_sec2_set_grant(&s_mgr, grant_id, salt, verifier, expires_uptime_s);
    xSemaphoreGive(s_mutex);
    return ok;
}

bool sec2_mgr_set_local_user(
    const char *username,
    const uint8_t salt[DKS_SEC2_SALT_LEN],
    const uint8_t verifier[DKS_SEC2_VERIFIER_LEN],
    uint32_t generation)
{
    if (!s_mutex) {
        return false;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool ok = dks_sec2_set_break_glass_user(&s_mgr, username, salt, verifier, generation);
    xSemaphoreGive(s_mutex);
    return ok;
}

void sec2_mgr_on_ws_disconnect(void)
{
    if (!s_mutex) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    dks_sec2_on_ws_disconnect(&s_mgr);
    xSemaphoreGive(s_mutex);
}

void sec2_mgr_tick(uint64_t now_s)
{
    if (!s_mutex) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    uint32_t expired_mask = dks_sec2_tick(&s_mgr, now_s);
    for (int i = 0; i < DKS_SEC2_TRANSPORT_COUNT; i++) {
        if ((expired_mask & (1U << i)) != 0U) {
            close_protocomm_locked((dks_sec2_transport_t)i);
        }
    }
    xSemaphoreGive(s_mutex);
}

bool sec2_mgr_is_session_active(dks_sec2_transport_t transport)
{
    if (!s_mutex || (unsigned)transport >= DKS_SEC2_TRANSPORT_COUNT) {
        return false;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    dks_sec2_session_state_t st = s_mgr.instances[transport].state;
    xSemaphoreGive(s_mutex);
    return (st == DKS_SEC2_STATE_HANDSHAKING || st == DKS_SEC2_STATE_AUTHENTICATED);
}

bool sec2_mgr_is_session_authenticated(dks_sec2_transport_t transport)
{
    if (!s_mutex || (unsigned)transport >= DKS_SEC2_TRANSPORT_COUNT) {
        return false;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    dks_sec2_session_state_t st = s_mgr.instances[transport].state;
    xSemaphoreGive(s_mutex);
    return (st == DKS_SEC2_STATE_AUTHENTICATED);
}

uint32_t sec2_mgr_get_session_cookie(dks_sec2_transport_t transport)
{
    if (!s_mutex || (unsigned)transport >= DKS_SEC2_TRANSPORT_COUNT) {
        return 0U;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    uint32_t c = s_mgr.instances[transport].cookie;
    xSemaphoreGive(s_mutex);
    return c;
}

void sec2_mgr_close_transport_session(dks_sec2_transport_t transport)
{
    if (!s_mutex || (unsigned)transport >= DKS_SEC2_TRANSPORT_COUNT) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    close_protocomm_locked(transport);
    dks_sec2_close_session(&s_mgr, transport);
    xSemaphoreGive(s_mutex);
}

dks_sec2_msg_type_t sec2_mgr_classify_session_msg(const uint8_t *buf, size_t len)
{
    if (!buf || len == 0U) {
        return DKS_SEC2_MSG_INVALID;
    }

    SessionData *sd = session_data__unpack(NULL, len, buf);
    if (!sd) {
        return DKS_SEC2_MSG_INVALID;
    }

    dks_sec2_msg_type_t res = DKS_SEC2_MSG_INVALID;
    if (sd->sec_ver == SEC_SCHEME_VERSION__SecScheme2 &&
        sd->proto_case == SESSION_DATA__PROTO_SEC2 &&
        sd->sec2 != NULL) {
        if (sd->sec2->msg == SEC2_MSG_TYPE__S2Session_Command0 &&
            sd->sec2->payload_case == SEC2_PAYLOAD__PAYLOAD_SC0 &&
            sd->sec2->sc0 != NULL) {
            res = DKS_SEC2_MSG_CMD0;
        } else if (sd->sec2->msg == SEC2_MSG_TYPE__S2Session_Command1 &&
                   sd->sec2->payload_case == SEC2_PAYLOAD__PAYLOAD_SC1 &&
                   sd->sec2->sc1 != NULL) {
            res = DKS_SEC2_MSG_CMD1;
        }
    }

    session_data__free_unpacked(sd, NULL);
    return res;
}

void sec2_mgr_request_logout(dks_sec2_transport_t transport)
{
    if (!s_mutex || (unsigned)transport >= DKS_SEC2_TRANSPORT_COUNT) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_logout_req[transport] = true;
    xSemaphoreGive(s_mutex);
}

void sec2_mgr_handle_request(
    dks_sec2_transport_t transport,
    bool cookie_present,
    uint32_t cookie_val,
    dks_sec2_msg_type_t msg_type,
    const uint8_t *inbuf,
    size_t inlen,
    sec2_mgr_reply_t *out_reply)
{
    if (!out_reply) {
        return;
    }
    memset(out_reply, 0, sizeof(*out_reply));

    if (!s_mutex || (unsigned)transport >= DKS_SEC2_TRANSPORT_COUNT || !s_pc[transport]) {
        out_reply->http_status = 500;
        out_reply->error_code = "internal_error";
        return;
    }

    uint64_t now_s = get_uptime_s();
    uint32_t next_cookie = esp_random();
    if (next_cookie == 0U) {
        next_cookie = 1U;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);

    if (s_req_busy[transport]) {
        out_reply->http_status = 409;
        out_reply->error_code = "busy";
        xSemaphoreGive(s_mutex);
        return;
    }

    uint32_t expired_mask = dks_sec2_tick(&s_mgr, now_s);
    for (int i = 0; i < DKS_SEC2_TRANSPORT_COUNT; i++) {
        if ((expired_mask & (1U << i)) != 0U) {
            close_protocomm_locked((dks_sec2_transport_t)i);
        }
    }

    dks_sec2_decision_t dec = dks_sec2_eval_request(
        &s_mgr,
        transport,
        cookie_present,
        cookie_val,
        msg_type,
        inlen,
        now_s,
        next_cookie);

    if (dec.close_protocomm) {
        close_protocomm_locked(transport);
    }

    if (dec.action == DKS_SEC2_ACTION_REJECT) {
        out_reply->http_status = dec.http_status;
        out_reply->error_code = dec.error_code;
        out_reply->retry_after_s = dec.retry_after_s;
        out_reply->cookie_op = dec.cookie_op;
        xSemaphoreGive(s_mutex);
        return;
    }

    if (dec.action == DKS_SEC2_ACTION_OPEN_SESSION ||
        dec.action == DKS_SEC2_ACTION_REPLACE_SESSION) {
        close_protocomm_locked(transport);

        const dks_sec2_cred_slot_t *cred = dks_sec2_get_active_cred(&s_mgr, transport);
        if (!cred || cred->source == DKS_SEC2_CRED_NONE) {
            dks_sec2_close_session(&s_mgr, transport);
            out_reply->http_status = 403;
            out_reply->error_code = "auth_not_configured";
            out_reply->cookie_op = DKS_SEC2_COOKIE_CLEAR;
            xSemaphoreGive(s_mutex);
            return;
        }

        sync_params_locked(transport);
        esp_err_t open_err = protocomm_open_session(s_pc[transport], dec.new_cookie);
        if (open_err != ESP_OK) {
            dks_sec2_close_session(&s_mgr, transport);
            out_reply->http_status = 500;
            out_reply->error_code = "internal_error";
            out_reply->cookie_op = DKS_SEC2_COOKIE_CLEAR;
            xSemaphoreGive(s_mutex);
            return;
        }
        s_has_open_sid[transport] = true;
        s_open_sid[transport] = dec.new_cookie;
    }

    const char *ep_name = (msg_type == DKS_SEC2_MSG_APP_CMD)
                              ? SEC2_PROV_EP_NAME
                              : SEC2_SESSION_EP_NAME;
    uint8_t *resp_buf = NULL;
    ssize_t resp_len = 0;
    protocomm_t *pc = s_pc[transport];
    const uint32_t sid = s_open_sid[transport];
    s_req_busy[transport] = true;
    s_logout_req[transport] = false;
    xSemaphoreGive(s_mutex);

    esp_err_t req_err = protocomm_req_handle(
        pc,
        ep_name,
        sid,
        inbuf,
        (ssize_t)inlen,
        &resp_buf,
        &resp_len);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_req_busy[transport] = false;
    if (s_close_deferred[transport]) {
        /* Session was closed/expired while the request ran: discard the reply. */
        s_close_deferred[transport] = false;
        s_logout_req[transport] = false;
        close_protocomm_locked(transport);
        dks_sec2_close_session(&s_mgr, transport);
        free(resp_buf);
        out_reply->http_status = 401;
        out_reply->error_code = "sec2_session_expired";
        out_reply->cookie_op = DKS_SEC2_COOKIE_CLEAR;
        xSemaphoreGive(s_mutex);
        return;
    }

    if (msg_type == DKS_SEC2_MSG_CMD0) {
        if (req_err != ESP_OK || !resp_buf || resp_len <= 0) {
            close_protocomm_locked(transport);
            dks_sec2_close_session(&s_mgr, transport);
            free(resp_buf);
            out_reply->http_status = 400;
            out_reply->error_code = "sec2_invalid_payload";
            out_reply->cookie_op = DKS_SEC2_COOKIE_CLEAR;
        } else {
            out_reply->http_status = 200;
            out_reply->cookie_op = dec.cookie_op;
            out_reply->new_cookie = dec.new_cookie;
            out_reply->outbuf = resp_buf;
            out_reply->outlen = (size_t)resp_len;
        }
    } else if (msg_type == DKS_SEC2_MSG_CMD1) {
        bool ok = (req_err == ESP_OK && resp_buf && resp_len > 0);
        dks_sec2_cmd1_result_t c1 = dks_sec2_on_cmd1_result(&s_mgr, transport, ok, now_s);
        if (!c1.authenticated) {
            close_protocomm_locked(transport);
            free(resp_buf);
            out_reply->http_status = c1.http_status;
            out_reply->error_code = c1.error_code;
            out_reply->retry_after_s = c1.backoff_s;
            out_reply->cookie_op = c1.cookie_op;
        } else {
            out_reply->http_status = 200;
            out_reply->cookie_op = c1.cookie_op;
            out_reply->outbuf = resp_buf;
            out_reply->outlen = (size_t)resp_len;
        }
    } else {
        /* DKS_SEC2_MSG_APP_CMD */
        if (req_err != ESP_OK || !resp_buf || resp_len <= 0) {
            close_protocomm_locked(transport);
            dks_sec2_close_session(&s_mgr, transport);
            free(resp_buf);
            out_reply->http_status = 400;
            out_reply->error_code = "sec2_invalid_payload";
            out_reply->cookie_op = DKS_SEC2_COOKIE_CLEAR;
        } else {
            out_reply->http_status = 200;
            out_reply->outbuf = resp_buf;
            out_reply->outlen = (size_t)resp_len;
            if (s_logout_req[transport]) {
                /* {"op":"logout"}: deliver this reply, then end the session and clear the cookie. */
                s_logout_req[transport] = false;
                close_protocomm_locked(transport);
                dks_sec2_close_session(&s_mgr, transport);
                out_reply->cookie_op = DKS_SEC2_COOKIE_CLEAR;
            }
        }
    }

    xSemaphoreGive(s_mutex);
}

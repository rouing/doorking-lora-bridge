#include "prov_ble.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bridge_proto.h"
#include "config_store.h"
#include "device_identity.h"
#include "dks_ota_policy.h"
#include "dks_sec2_session.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_att.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "prov_mgr.h"
#include "sec2_mgr.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "mbedtls/platform_util.h"
#include "ota_mgr.h"

static const char *TAG = "prov_ble";

static uint16_t mbuf_pktlen(const struct os_mbuf *om)
{
    /* NimBLE OS_MBUF_PKTLEN macro computes packet header pointer via void* and uintptr_t past om_data. */
    /* NOLINTNEXTLINE(bugprone-casting-through-void,performance-no-int-to-ptr,clang-analyzer-security.ArrayBound) */
    return OS_MBUF_PKTLEN(om);
}

#define BLE_RX_BUF_SIZE 2048
#define BLE_RESP_BUF_SIZE 1024
#define BLE_NOTIFY_MAX_ATTEMPTS 3U
#define BLE_NOTIFY_RETRY_MS 15U

/* d9a40000-7b3c-4f2e-9a1d-6c8e5f102b00 (little-endian) */
static const ble_uuid128_t k_svc_uuid =
    BLE_UUID128_INIT(0x00, 0x2b, 0x10, 0x5f, 0x8e, 0x6c, 0x1d, 0x9a, 0x2e, 0x4f, 0x3c, 0x7b, 0x00, 0x00, 0xa4, 0xd9);

/* d9a40001-7b3c-4f2e-9a1d-6c8e5f102b00 (little-endian) */
static const ble_uuid128_t k_chr_info_uuid =
    BLE_UUID128_INIT(0x00, 0x2b, 0x10, 0x5f, 0x8e, 0x6c, 0x1d, 0x9a, 0x2e, 0x4f, 0x3c, 0x7b, 0x01, 0x00, 0xa4, 0xd9);

/* d9a40002-7b3c-4f2e-9a1d-6c8e5f102b00 (little-endian) */
static const ble_uuid128_t k_chr_ctrl_uuid =
    BLE_UUID128_INIT(0x00, 0x2b, 0x10, 0x5f, 0x8e, 0x6c, 0x1d, 0x9a, 0x2e, 0x4f, 0x3c, 0x7b, 0x02, 0x00, 0xa4, 0xd9);

/* d9a40003-7b3c-4f2e-9a1d-6c8e5f102b00 (little-endian): bulk OTA data */
static const ble_uuid128_t k_chr_ota_uuid =
    BLE_UUID128_INIT(0x00, 0x2b, 0x10, 0x5f, 0x8e, 0x6c, 0x1d, 0x9a, 0x2e, 0x4f, 0x3c, 0x7b, 0x03, 0x00, 0xa4, 0xd9);

#define BLE_OTA_NOTIFY_STEP 16384U
#define BLE_OTA_PKT_MAX 512U

static bool s_ble_inited = false;
static atomic_bool s_ble_synced = false;
static atomic_bool s_ble_running = false;
static uint8_t s_own_addr_type = 0;
static uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_ctrl_val_handle = 0;
static uint16_t s_ota_val_handle = 0;
static atomic_bool s_ota_notify_enabled = false;
static uint8_t s_ota_pkt[BLE_OTA_PKT_MAX];
static uint16_t s_conn_mtu = 23;
static atomic_bool s_notify_enabled = false;
static char s_ble_name[24];

static char s_rx_buf[BLE_RX_BUF_SIZE];
static size_t s_rx_len = 0;
/* Shared dispatch buffer for both plain-text/JSON and Sec2 paths (sequential on NimBLE host task). */
static char s_rx_dispatch_buf[BLE_RX_BUF_SIZE];

static uint8_t s_ble_sec2_rx_buf[BLE_RX_BUF_SIZE];
static uint8_t s_ble_sec2_hdr[3];
static size_t s_ble_sec2_hdr_have = 0;
static uint8_t s_ble_sec2_rx_ch = 0;
static uint16_t s_ble_sec2_expected = 0;
static size_t s_ble_sec2_have = 0;

static char s_cached_info[BLE_RESP_BUF_SIZE];
static size_t s_cached_info_len = 0;
static bool s_cached_info_valid = false;

static void start_advertising(void);

/* Guards s_conn_handle, s_rx_buf/s_rx_len, sec2 RX state/buffer, and s_cached_info* against
 * start/stop (supervisor, admin, console tasks) racing the NimBLE host task. Bounded, non-blocking
 * copy/scan/zeroize only (including os_mbuf_copydata); no FreeRTOS, logging, notify or allocation calls. */
static portMUX_TYPE s_ble_state_mux = portMUX_INITIALIZER_UNLOCKED;

static void reset_sec2_rx_locked(void)
{
    mbedtls_platform_zeroize(s_ble_sec2_rx_buf, sizeof(s_ble_sec2_rx_buf));
    s_ble_sec2_hdr_have = 0;
    s_ble_sec2_rx_ch = 0;
    s_ble_sec2_expected = 0;
    s_ble_sec2_have = 0;
}

/* Reset and wipe RX line buffer and sec2 framing atomically. */
static void reset_all_rx(void)
{
    portENTER_CRITICAL(&s_ble_state_mux);
    mbedtls_platform_zeroize(s_rx_buf, sizeof(s_rx_buf));
    s_rx_len = 0;
    reset_sec2_rx_locked();
    portEXIT_CRITICAL(&s_ble_state_mux);
}

static void set_conn_handle(uint16_t h)
{
    portENTER_CRITICAL(&s_ble_state_mux);
    s_conn_handle = h;
    portEXIT_CRITICAL(&s_ble_state_mux);
}

static uint16_t get_conn_handle(void)
{
    portENTER_CRITICAL(&s_ble_state_mux);
    uint16_t h = s_conn_handle;
    portEXIT_CRITICAL(&s_ble_state_mux);
    return h;
}

static void clear_cached_info(void)
{
    portENTER_CRITICAL(&s_ble_state_mux);
    s_cached_info_valid = false;
    s_cached_info_len = 0;
    s_cached_info[0] = '\0';
    portEXIT_CRITICAL(&s_ble_state_mux);
}

static bool is_complete_json_object(const char *buf, size_t len)
{
    size_t i = 0;
    while (i < len && (buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\r' || buf[i] == '\n')) {
        i++;
    }
    if (i >= len || buf[i] != '{') {
        return false;
    }

    int depth = 0;
    bool in_str = false;
    bool esc = false;
    for (; i < len; i++) {
        char c = buf[i];
        if (in_str) {
            if (esc) {
                esc = false;
            } else if (c == '\\') {
                esc = true;
            } else if (c == '"') {
                in_str = false;
            }
        } else {
            if (c == '"') {
                in_str = true;
            } else if (c == '{') {
                depth++;
            } else if (c == '}') {
                depth--;
                if (depth == 0) {
                    return true;
                }
            }
        }
    }
    return false;
}

static void send_notify_chunked(const char *data, size_t len)
{
    const uint16_t conn = get_conn_handle();
    if (conn == BLE_HS_CONN_HANDLE_NONE || !atomic_load_explicit(&s_notify_enabled, memory_order_acquire) || !data ||
        len == 0) {
        return;
    }

    size_t chunk_max = (s_conn_mtu > 3) ? (size_t)(s_conn_mtu - 3) : 20;
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > chunk_max) {
            chunk = chunk_max;
        }
        int rc = 0;
        for (unsigned attempt = 0; attempt < BLE_NOTIFY_MAX_ATTEMPTS; attempt++) {
            if (attempt != 0U) {
                vTaskDelay(pdMS_TO_TICKS(BLE_NOTIFY_RETRY_MS));
            }
            struct os_mbuf *om = ble_hs_mbuf_from_flat(data + off, (uint16_t)chunk);
            /* NimBLE consumes om on every return path. */
            rc = om ? ble_gatts_notify_custom(conn, s_ctrl_val_handle, om) : BLE_HS_ENOMEM;
            if (rc != BLE_HS_ENOMEM && rc != BLE_HS_EBUSY) {
                break;
            }
        }
        if (rc != 0) {
            ESP_LOGW(TAG, "BLE notification failed (rc=%d); terminating connection", rc);
            (void)ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
            return;
        }
        off += chunk;
    }
}

static void send_sec2_channel_reply(uint8_t ch, const sec2_mgr_reply_t *rep)
{
    if (rep->http_status == 200 && rep->outbuf && rep->outlen > 0U) {
        uint8_t *pkt = (uint8_t *)malloc(rep->outlen + 3U);
        if (!pkt) {
            return;
        }
        pkt[0] = ch;
        pkt[1] = (uint8_t)((rep->outlen >> 8) & 0xFFU);
        pkt[2] = (uint8_t)(rep->outlen & 0xFFU);
        memcpy(pkt + 3, rep->outbuf, rep->outlen);
        send_notify_chunked((const char *)pkt, rep->outlen + 3U);
        free(pkt);
        return;
    }

    char err_buf[164];
    int n = snprintf(err_buf + 3, sizeof(err_buf) - 3, "{\"ok\":false,\"error\":\"%s\"}",
                     rep->error_code ? rep->error_code : "internal_error");
    if (n > 0 && (size_t)n < sizeof(err_buf) - 3) {
        size_t json_len = (size_t)n;
        err_buf[0] = (char)ch;
        err_buf[1] = (char)((json_len >> 8) & 0xFFU);
        err_buf[2] = (char)(json_len & 0xFFU);
        send_notify_chunked(err_buf, json_len + 3U);
    }
}

static void process_rx_command(const char *cmd_str)
{
    char resp[BLE_RESP_BUF_SIZE];
    esp_err_t err = prov_mgr_handle_json(DKS_CARRIER_BLE, cmd_str, resp, sizeof(resp) - 2);
    if (err != ESP_OK) {
        snprintf(resp, sizeof(resp) - 2, "{\"ok\":false,\"error\":\"internal_error\"}");
    }
    size_t len = strlen(resp);
    resp[len++] = '\n';
    resp[len] = '\0';
    send_notify_chunked(resp, len);
}

static int gatt_info_access_cb(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    char info_buf[BLE_RESP_BUF_SIZE];
    size_t info_len = 0;

    portENTER_CRITICAL(&s_ble_state_mux);
    bool valid = s_cached_info_valid;
    if (valid) {
        info_len = s_cached_info_len;
        memcpy(info_buf, s_cached_info, info_len);
        info_buf[info_len] = '\0';
    }
    portEXIT_CRITICAL(&s_ble_state_mux);

    if (!valid) {
        if (prov_mgr_build_info_json(info_buf, sizeof(info_buf), false) != ESP_OK) {
            clear_cached_info();
            return BLE_ATT_ERR_UNLIKELY;
        }
        info_len = strlen(info_buf);
        portENTER_CRITICAL(&s_ble_state_mux);
        memcpy(s_cached_info, info_buf, info_len + 1U);
        s_cached_info_len = info_len;
        s_cached_info_valid = true;
        portEXIT_CRITICAL(&s_ble_state_mux);
    }

    int rc = os_mbuf_append(ctxt->om, info_buf, (uint16_t)info_len);
    return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int gatt_ctrl_access_cb(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    uint16_t om_len = mbuf_pktlen(ctxt->om);
    if (om_len == 0) {
        return 0;
    }

    if (config_store_is_linked()) {
        size_t off = 0U;
        const char *err_code = NULL;
        size_t payload_len = 0; /* nonzero once a full frame is in s_rx_dispatch_buf */

        portENTER_CRITICAL(&s_ble_state_mux);
        if (s_ble_sec2_hdr_have < 3U) {
            size_t need = 3U - s_ble_sec2_hdr_have;
            size_t take = (om_len < need) ? (size_t)om_len : need;
            if (os_mbuf_copydata(ctxt->om, 0, (int)take, s_ble_sec2_hdr + s_ble_sec2_hdr_have) != 0) {
                reset_sec2_rx_locked();
                portEXIT_CRITICAL(&s_ble_state_mux);
                return BLE_ATT_ERR_UNLIKELY;
            }
            s_ble_sec2_hdr_have += take;
            off += take;

            if (s_ble_sec2_hdr_have == 3U) {
                s_ble_sec2_rx_ch = s_ble_sec2_hdr[0];
                s_ble_sec2_expected = (uint16_t)(((uint16_t)s_ble_sec2_hdr[1] << 8) | (uint16_t)s_ble_sec2_hdr[2]);
                if (s_ble_sec2_rx_ch != 0x01U && s_ble_sec2_rx_ch != 0x02U) {
                    err_code = "auth_required";
                } else if (s_ble_sec2_expected > BLE_RX_BUF_SIZE) {
                    err_code = "request_too_large";
                } else if (s_ble_sec2_expected == 0U) {
                    err_code = "sec2_invalid_payload";
                }
            }
        }
        if (err_code == NULL && off < (size_t)om_len) {
            size_t avail = (size_t)om_len - off;
            if (avail > (size_t)s_ble_sec2_expected - s_ble_sec2_have) {
                err_code = "sec2_invalid_payload";
            } else if (os_mbuf_copydata(ctxt->om, (int)off, (int)avail, s_ble_sec2_rx_buf + s_ble_sec2_have) != 0) {
                reset_sec2_rx_locked();
                portEXIT_CRITICAL(&s_ble_state_mux);
                return BLE_ATT_ERR_UNLIKELY;
            } else {
                s_ble_sec2_have += avail;
            }
        }
        const uint8_t ch = s_ble_sec2_rx_ch;
        if (err_code != NULL) {
            reset_sec2_rx_locked();
        } else if (s_ble_sec2_hdr_have == 3U && s_ble_sec2_have == (size_t)s_ble_sec2_expected) {
            payload_len = s_ble_sec2_have;
            memcpy(s_rx_dispatch_buf, s_ble_sec2_rx_buf, payload_len);
            reset_sec2_rx_locked();
        }
        portEXIT_CRITICAL(&s_ble_state_mux);

        if (err_code != NULL && ch != 0x01U && ch != 0x02U) {
            /* Not a Sec2 client: reply in plain newline-delimited JSON. */
            const char *auth_err = "{\"ok\":false,\"error\":\"auth_required\"}\n";
            send_notify_chunked(auth_err, strlen(auth_err));
            return 0;
        }
        if (err_code != NULL) {
            sec2_mgr_reply_t err_rep = {.http_status = 400, .error_code = err_code};
            send_sec2_channel_reply(ch, &err_rep);
            return 0;
        }
        if (payload_len == 0U) {
            return 0;
        }

        uint8_t *frame = (uint8_t *)s_rx_dispatch_buf;
        dks_sec2_msg_type_t mtype =
            (ch == 0x01U) ? sec2_mgr_classify_session_msg(frame, payload_len) : DKS_SEC2_MSG_APP_CMD;
        sec2_mgr_reply_t rep = {.http_status = 400, .error_code = "sec2_invalid_payload"};
        if (mtype != DKS_SEC2_MSG_INVALID) {
            uint32_t cookie = sec2_mgr_get_session_cookie(DKS_SEC2_TRANSPORT_BLE);
            sec2_mgr_handle_request(DKS_SEC2_TRANSPORT_BLE, (mtype != DKS_SEC2_MSG_CMD0) && (cookie != 0U), cookie,
                                    mtype, frame, payload_len, &rep);
        }
        mbedtls_platform_zeroize(s_rx_dispatch_buf, sizeof(s_rx_dispatch_buf));
        send_sec2_channel_reply(ch, &rep);
        free(rep.outbuf);
        return 0;
    }

    portENTER_CRITICAL(&s_ble_state_mux);
    if (s_rx_len + om_len >= BLE_RX_BUF_SIZE) {
        mbedtls_platform_zeroize(s_rx_buf, sizeof(s_rx_buf));
        s_rx_len = 0;
        portEXIT_CRITICAL(&s_ble_state_mux);
        ESP_LOGW(TAG, "BLE control RX buffer overflow; resetting");
        const char *ovf = "{\"ok\":false,\"error\":\"request_too_large\"}\n";
        send_notify_chunked(ovf, strlen(ovf));
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }

    if (os_mbuf_copydata(ctxt->om, 0, (int)om_len, s_rx_buf + s_rx_len) != 0) {
        mbedtls_platform_zeroize(s_rx_buf, sizeof(s_rx_buf));
        s_rx_len = 0;
        portEXIT_CRITICAL(&s_ble_state_mux);
        return BLE_ATT_ERR_UNLIKELY;
    }
    s_rx_len += om_len;
    s_rx_buf[s_rx_len] = '\0';
    portEXIT_CRITICAL(&s_ble_state_mux);

    /* Process newline-delimited commands (if any) */
    while (true) {
        bool found_nl = false;
        bool have_cmd = false;
        portENTER_CRITICAL(&s_ble_state_mux);
        char *nl = memchr(s_rx_buf, '\n', s_rx_len);
        if (nl != NULL) {
            found_nl = true;
            size_t line_len = (size_t)(nl - s_rx_buf);
            size_t copy_len = line_len;
            if (copy_len > 0 && s_rx_buf[copy_len - 1] == '\r') {
                copy_len--;
            }
            if (copy_len > 0) {
                memcpy(s_rx_dispatch_buf, s_rx_buf, copy_len);
                s_rx_dispatch_buf[copy_len] = '\0';
                have_cmd = true;
            }
            size_t consumed = line_len + 1;
            size_t old_len = s_rx_len;
            size_t rem = old_len - consumed;
            if (rem > 0) {
                memmove(s_rx_buf, s_rx_buf + consumed, rem);
            }
            s_rx_len = rem;
            /* Wipe the consumed command (and stale tail left by memmove). */
            mbedtls_platform_zeroize(s_rx_buf + rem, old_len + 1U - rem);
        }
        portEXIT_CRITICAL(&s_ble_state_mux);

        if (!found_nl) {
            break;
        }
        if (have_cmd) {
            process_rx_command(s_rx_dispatch_buf);
            mbedtls_platform_zeroize(s_rx_dispatch_buf, sizeof(s_rx_dispatch_buf));
        }
    }

    /* Also accept a single-write complete JSON object without trailing newline */
    bool have_json = false;
    portENTER_CRITICAL(&s_ble_state_mux);
    if (s_rx_len > 0 && is_complete_json_object(s_rx_buf, s_rx_len)) {
        memcpy(s_rx_dispatch_buf, s_rx_buf, s_rx_len);
        s_rx_dispatch_buf[s_rx_len] = '\0';
        mbedtls_platform_zeroize(s_rx_buf, s_rx_len + 1U);
        s_rx_len = 0;
        have_json = true;
    }
    portEXIT_CRITICAL(&s_ble_state_mux);

    if (have_json) {
        process_rx_command(s_rx_dispatch_buf);
        mbedtls_platform_zeroize(s_rx_dispatch_buf, sizeof(s_rx_dispatch_buf));
    }

    return 0;
}

static void ota_notify_json(const char *json)
{
    const uint16_t conn = get_conn_handle();
    if (conn == BLE_HS_CONN_HANDLE_NONE || !atomic_load_explicit(&s_ota_notify_enabled, memory_order_acquire)) {
        return;
    }
    struct os_mbuf *om = ble_hs_mbuf_from_flat(json, (uint16_t)strlen(json));
    if (om && ble_gatts_notify_custom(conn, s_ota_val_handle, om) != 0) {
        ESP_LOGW(TAG, "OTA notify failed");
    }
}

/* Packet: u32 little-endian offset + payload. Progress/errors reported via notify. */
static int gatt_ota_access_cb(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (!dks_ota_ble_write_allowed(config_store_is_linked(),
                                   sec2_mgr_is_session_authenticated(DKS_SEC2_TRANSPORT_BLE))) {
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    }
    uint16_t om_len = mbuf_pktlen(ctxt->om);
    if (om_len < 5U || om_len > BLE_OTA_PKT_MAX) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    uint16_t got = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, s_ota_pkt, sizeof(s_ota_pkt), &got) != 0 || got != om_len) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    uint32_t offset = (uint32_t)s_ota_pkt[0] | ((uint32_t)s_ota_pkt[1] << 8U) | ((uint32_t)s_ota_pkt[2] << 16U) |
                      ((uint32_t)s_ota_pkt[3] << 24U);
    size_t payload_len = (size_t)om_len - 4U;

    char err[24];
    size_t expected = 0U;
    esp_err_t rc = ota_mgr_local_write(DKS_OTA_LOCAL_TRANSPORT_BLE, (size_t)offset, s_ota_pkt + 4, payload_len,
                                       &expected, err, sizeof(err));
    char json[96];
    if (rc != ESP_OK) {
        snprintf(json, sizeof(json), "{\"ok\":false,\"error\":\"%s\",\"expectedOffset\":%u}", err, (unsigned)expected);
        ota_notify_json(json);
        return 0;
    }
    ota_status_t st;
    ota_mgr_get_status(&st);
    size_t before = (size_t)offset;
    size_t after = expected;
    if ((before / BLE_OTA_NOTIFY_STEP) != (after / BLE_OTA_NOTIFY_STEP) || after >= (size_t)st.total_bytes) {
        snprintf(json, sizeof(json), "{\"ok\":true,\"offset\":%u}", (unsigned)after);
        ota_notify_json(json);
    }
    return 0;
}

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &k_svc_uuid.u,
        .characteristics =
            (struct ble_gatt_chr_def[]){
                {
                    .uuid = &k_chr_info_uuid.u,
                    .access_cb = gatt_info_access_cb,
                    .flags = BLE_GATT_CHR_F_READ,
                },
                {
                    .uuid = &k_chr_ctrl_uuid.u,
                    .access_cb = gatt_ctrl_access_cb,
                    .val_handle = &s_ctrl_val_handle,
                    /* Do not set BLE_GATT_CHR_F_WRITE_ENC: Windows Chrome Web Bluetooth fails
                     * unbonded Just-Works OS pairing with "Authentication failed." Post-link
                     * commands are end-to-end encrypted & authenticated by Protocomm Security 2
                     * (SRP6a 3072-bit + AES-256-GCM), matching Espressif's protocomm_ble. */
                    .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY,
                },
                {
                    .uuid = &k_chr_ota_uuid.u,
                    .access_cb = gatt_ota_access_cb,
                    .val_handle = &s_ota_val_handle,
                    /* Writes are only accepted while a local OTA session is open; that session
                     * is created by the Security 2-gated ota_begin control op. */
                    .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
                },
                {0},
            },
    },
    {0},
};

static int ble_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            set_conn_handle(event->connect.conn_handle);
            s_conn_mtu = ble_att_mtu(event->connect.conn_handle);
            atomic_store_explicit(&s_notify_enabled, false, memory_order_release);
            reset_all_rx();
            clear_cached_info();
            ESP_LOGI(TAG, "BLE client connected (handle=%u, mtu=%u)", event->connect.conn_handle, s_conn_mtu);
        } else {
            ESP_LOGW(TAG, "BLE connect failed (status=%d); resuming advertising", event->connect.status);
            if (atomic_load_explicit(&s_ble_running, memory_order_acquire)) {
                start_advertising();
            }
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "BLE client disconnected (reason=%d)", event->disconnect.reason);
        set_conn_handle(BLE_HS_CONN_HANDLE_NONE);
        s_conn_mtu = 23;
        if (ota_mgr_local_is_active()) {
            ota_mgr_local_abort(DKS_OTA_LOCAL_TRANSPORT_BLE);
        }
        atomic_store_explicit(&s_ota_notify_enabled, false, memory_order_release);
        atomic_store_explicit(&s_notify_enabled, false, memory_order_release);
        reset_all_rx();
        clear_cached_info();
        sec2_mgr_close_transport_session(DKS_SEC2_TRANSPORT_BLE);
        if (atomic_load_explicit(&s_ble_running, memory_order_acquire)) {
            start_advertising();
        }
        break;

    case BLE_GAP_EVENT_MTU:
        s_conn_mtu = event->mtu.value;
        ESP_LOGI(TAG, "BLE ATT MTU updated: %u", s_conn_mtu);
        break;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_ctrl_val_handle) {
            atomic_store_explicit(&s_notify_enabled, (event->subscribe.cur_notify != 0), memory_order_release);
            ESP_LOGI(TAG, "BLE control notifications %s",
                     atomic_load_explicit(&s_notify_enabled, memory_order_acquire) ? "enabled" : "disabled");
        } else if (event->subscribe.attr_handle == s_ota_val_handle) {
            atomic_store_explicit(&s_ota_notify_enabled, (event->subscribe.cur_notify != 0), memory_order_release);
        }
        break;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (atomic_load_explicit(&s_ble_running, memory_order_acquire) &&
            get_conn_handle() == BLE_HS_CONN_HANDLE_NONE) {
            start_advertising();
        }
        break;

    default:
        break;
    }

    return 0;
}

static void start_advertising(void)
{
    struct ble_hs_adv_fields fields;
    memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = (ble_uuid128_t *)&k_svc_uuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_set_fields failed (rc=%d)", rc);
        return;
    }

    /* Place complete local name in scan response (zero secrets in adv/scan rsp) */
    struct ble_hs_adv_fields rsp_fields;
    memset(&rsp_fields, 0, sizeof(rsp_fields));
    rsp_fields.name = (uint8_t *)s_ble_name;
    rsp_fields.name_len = (uint8_t)strlen(s_ble_name);
    rsp_fields.name_is_complete = 1;

    rc = ble_gap_adv_rsp_set_fields(&rsp_fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_rsp_set_fields failed (rc=%d)", rc);
        return;
    }

    struct ble_gap_adv_params adv_params;
    memset(&adv_params, 0, sizeof(adv_params));
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv_params.itvl_min = 0x0140; /* 200 ms (0.625 ms units) */
    adv_params.itvl_max = 0x0320; /* 500 ms */

    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &adv_params, ble_gap_event_cb, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "ble_gap_adv_start failed (rc=%d)", rc);
    } else {
        ESP_LOGI(TAG, "BLE advertising started as '%s'", s_ble_name);
    }
}

static void ble_on_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE host reset (reason=%d)", reason);
    set_conn_handle(BLE_HS_CONN_HANDLE_NONE);
    s_conn_mtu = 23;
    atomic_store_explicit(&s_notify_enabled, false, memory_order_release);
    reset_all_rx();
    clear_cached_info();
    sec2_mgr_close_transport_session(DKS_SEC2_TRANSPORT_BLE);
}

static void ble_on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_util_ensure_addr failed (rc=%d)", rc);
        return;
    }

    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_id_infer_auto failed (rc=%d)", rc);
        return;
    }

    atomic_store_explicit(&s_ble_synced, true, memory_order_release);
    if (atomic_load_explicit(&s_ble_running, memory_order_acquire)) {
        start_advertising();
    }
}

static void ble_host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t prov_ble_init(void)
{
    if (s_ble_inited) {
        return ESP_OK;
    }

    char suffix[5];
    device_identity_get_short_suffix(suffix);
    snprintf(s_ble_name, sizeof(s_ble_name), "DKS-Bridge-%s", suffix);

    /* Hosted VHCI stack is initialized by esp_hosted_bt_host_stack_setup() in app_main() */
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init failed: %s", esp_err_to_name(err));
        return err;
    }

    ble_hs_cfg.reset_cb = ble_on_reset;
    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_sc_only = 1;
    ble_hs_cfg.sm_bonding = 0;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    (void)ble_att_set_preferred_mtu(517);

    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_gatts_count_cfg(s_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_count_cfg failed (rc=%d)", rc);
        (void)nimble_port_deinit();
        return ESP_FAIL;
    }

    rc = ble_gatts_add_svcs(s_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_add_svcs failed (rc=%d)", rc);
        (void)nimble_port_deinit();
        return ESP_FAIL;
    }

    (void)ble_svc_gap_device_name_set(s_ble_name);

    s_ble_inited = true;
    nimble_port_freertos_init(ble_host_task);
    ESP_LOGI(TAG, "NimBLE persistent host initialized (%s)", s_ble_name);
    return ESP_OK;
}

esp_err_t prov_ble_start(void)
{
    if (!s_ble_inited) {
        esp_err_t err = prov_ble_init();
        if (err != ESP_OK) {
            return err;
        }
    }
    if (atomic_load_explicit(&s_ble_running, memory_order_acquire)) {
        return ESP_OK;
    }

    set_conn_handle(BLE_HS_CONN_HANDLE_NONE);
    s_conn_mtu = 23;
    atomic_store_explicit(&s_notify_enabled, false, memory_order_release);
    reset_all_rx();
    clear_cached_info();

    atomic_store_explicit(&s_ble_running, true, memory_order_release);
    if (atomic_load_explicit(&s_ble_synced, memory_order_acquire)) {
        start_advertising();
    }
    ESP_LOGI(TAG, "BLE advertising enabled (%s)", s_ble_name);
    return ESP_OK;
}

void prov_ble_stop(void)
{
    if (!atomic_load_explicit(&s_ble_running, memory_order_acquire)) {
        return;
    }

    atomic_store_explicit(&s_ble_running, false, memory_order_release);
    (void)ble_gap_adv_stop();
    const uint16_t stop_conn = get_conn_handle();
    if (stop_conn != BLE_HS_CONN_HANDLE_NONE) {
        (void)ble_gap_terminate(stop_conn, BLE_ERR_REM_USER_CONN_TERM);
    }
    sec2_mgr_close_transport_session(DKS_SEC2_TRANSPORT_BLE);

    set_conn_handle(BLE_HS_CONN_HANDLE_NONE);
    atomic_store_explicit(&s_notify_enabled, false, memory_order_release);
    reset_all_rx();
    clear_cached_info();
    ESP_LOGI(TAG, "BLE advertising stopped (persistent NimBLE host retained)");
}

bool prov_ble_is_running(void) { return atomic_load_explicit(&s_ble_running, memory_order_acquire); }

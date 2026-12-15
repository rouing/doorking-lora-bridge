#include "net_diag.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_task_wdt.h"
#include "eth_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/inet.h"
#include "lwip/ip_addr.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "ping/ping_sock.h"

#ifdef CONFIG_DKS_ENABLE_WIRELESS
#include "esp_wifi.h"
#include "wifi_mgr.h"
#endif

#define NET_DIAG_PING_DEFAULT_COUNT 4U
#define NET_DIAG_PING_MAX_COUNT     20U
#define NET_DIAG_PING_INTERVAL_MS   1000U
#define NET_DIAG_PING_TIMEOUT_MS    1000U
#define NET_DIAG_WDT_SLICE_MS       1000U
#define NET_DIAG_PING_STOP_WAIT_SLICES 10U
#define NET_DIAG_LINE_BUF_SZ        256U

typedef struct {
    net_diag_print_fn print_cb;
    void *user_ctx;
    SemaphoreHandle_t done_sem;
    uint32_t sum_rtt_ms;
    uint32_t ok_replies;
    uint32_t sent_count;
    uint32_t recv_count;
} net_diag_ping_ctx_t;

static void diag_printf(net_diag_print_fn cb, void *ctx, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void diag_printf(net_diag_print_fn cb, void *ctx, const char *fmt, ...)
{
    char buf[NET_DIAG_LINE_BUF_SZ] = {0};
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }

    if (cb) {
        cb(buf, ctx);
    } else {
        printf("%s\n", buf);
    }
}

static void ping_on_success(esp_ping_handle_t hdl, void *args)
{
    net_diag_ping_ctx_t *pctx = (net_diag_ping_ctx_t *)args;
    uint16_t seqno = 0;
    uint8_t ttl = 0;
    uint32_t elapsed_ms = 0;
    uint32_t recv_len = 0;
    ip_addr_t recv_addr;
    memset(&recv_addr, 0, sizeof(recv_addr));

    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_SEQNO, &seqno, sizeof(seqno));
    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_TTL, &ttl, sizeof(ttl));
    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_IPADDR, &recv_addr, sizeof(recv_addr));
    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_SIZE, &recv_len, sizeof(recv_len));
    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_TIMEGAP, &elapsed_ms, sizeof(elapsed_ms));

    pctx->sum_rtt_ms += elapsed_ms;
    pctx->ok_replies++;

    char ip_buf[IPADDR_STRLEN_MAX] = {0};
    if (!ipaddr_ntoa_r(&recv_addr, ip_buf, sizeof(ip_buf))) {
        snprintf(ip_buf, sizeof(ip_buf), "?");
    }

    diag_printf(pctx->print_cb, pctx->user_ctx,
                "%" PRIu32 " bytes from %s: icmp_seq=%u ttl=%u time=%" PRIu32 " ms",
                recv_len, ip_buf, (unsigned)seqno, (unsigned)ttl, elapsed_ms);
}

static void ping_on_timeout(esp_ping_handle_t hdl, void *args)
{
    net_diag_ping_ctx_t *pctx = (net_diag_ping_ctx_t *)args;
    uint16_t seqno = 0;
    ip_addr_t target_addr;
    memset(&target_addr, 0, sizeof(target_addr));

    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_SEQNO, &seqno, sizeof(seqno));
    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_IPADDR, &target_addr, sizeof(target_addr));

    char ip_buf[IPADDR_STRLEN_MAX] = {0};
    if (!ipaddr_ntoa_r(&target_addr, ip_buf, sizeof(ip_buf))) {
        snprintf(ip_buf, sizeof(ip_buf), "?");
    }

    diag_printf(pctx->print_cb, pctx->user_ctx,
                "Request timeout for icmp_seq=%u (%s)",
                (unsigned)seqno, ip_buf);
}

static void ping_on_end(esp_ping_handle_t hdl, void *args)
{
    net_diag_ping_ctx_t *pctx = (net_diag_ping_ctx_t *)args;
    uint32_t sent = 0;
    uint32_t recv = 0;

    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_REQUEST, &sent, sizeof(sent));
    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_REPLY, &recv, sizeof(recv));

    pctx->sent_count = sent;
    pctx->recv_count = recv;
    (void)xSemaphoreGive(pctx->done_sem);
}

static void format_esp_ip4(const esp_ip4_addr_t *addr, char *buf, size_t buf_sz)
{
    if (!addr || buf_sz == 0U) {
        return;
    }
    ip4_addr_t lwip_v4;
    lwip_v4.addr = addr->addr;
    if (!ip4addr_ntoa_r(&lwip_v4, buf, (int)buf_sz)) {
        snprintf(buf, buf_sz, "0.0.0.0");
    }
}

static void format_esp_ip_addr(const esp_ip_addr_t *addr, char *buf, size_t buf_sz)
{
    if (!addr || buf_sz == 0U) {
        return;
    }
#if CONFIG_LWIP_IPV6
    if (addr->type == ESP_IPADDR_TYPE_V6) {
        if (!inet_ntop(AF_INET6, addr->u_addr.ip6.addr, buf, (socklen_t)buf_sz)) {
            snprintf(buf, buf_sz, "::");
        }
        return;
    }
#endif
    format_esp_ip4(&addr->u_addr.ip4, buf, buf_sz);
}

static bool is_esp_ip_unset(const esp_ip_addr_t *addr)
{
    if (!addr) {
        return true;
    }
#if CONFIG_LWIP_IPV6
    if (addr->type == ESP_IPADDR_TYPE_V6) {
        return (addr->u_addr.ip6.addr[0] == 0U &&
                addr->u_addr.ip6.addr[1] == 0U &&
                addr->u_addr.ip6.addr[2] == 0U &&
                addr->u_addr.ip6.addr[3] == 0U);
    }
#endif
    return (addr->u_addr.ip4.addr == 0U);
}

esp_err_t net_diag_ping(const char *host, uint32_t count, net_diag_print_fn print_cb, void *ctx)
{
    if (!host || host[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    if (count == 0U) {
        count = NET_DIAG_PING_DEFAULT_COUNT;
    } else if (count > NET_DIAG_PING_MAX_COUNT) {
        count = NET_DIAG_PING_MAX_COUNT;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    bool wdt_sub = (esp_task_wdt_status(NULL) == ESP_OK);
    if (wdt_sub) {
        (void)esp_task_wdt_delete(NULL);
    }
    int gai_err = getaddrinfo(host, NULL, &hints, &res);
    if (wdt_sub) {
        (void)esp_task_wdt_add(NULL);
    }
    if (gai_err != 0 || !res) {
        if (res) {
            freeaddrinfo(res);
        }
#if LWIP_NETDB_HAS_GAI_STRERROR
        diag_printf(print_cb, ctx, "ping: cannot resolve %s: %s (err=%d)",
                    host, gai_strerror(gai_err), gai_err);
#else
        diag_printf(print_cb, ctx, "ping: cannot resolve %s (err=%d)", host, gai_err);
#endif
        return ESP_FAIL;
    }

    ip_addr_t target_addr;
    memset(&target_addr, 0, sizeof(target_addr));
    bool found = false;

    for (const struct addrinfo *p = res; p != NULL; p = p->ai_next) {
        if (p->ai_family == AF_INET && p->ai_addr && p->ai_addrlen >= sizeof(struct sockaddr_in)) {
            const struct sockaddr_in *sa4 = (const struct sockaddr_in *)p->ai_addr;
            inet_addr_to_ip4addr(ip_2_ip4(&target_addr), &sa4->sin_addr);
            IP_SET_TYPE_VAL(target_addr, IPADDR_TYPE_V4);
            found = true;
            break;
        }
#if CONFIG_LWIP_IPV6
        if (p->ai_family == AF_INET6 && p->ai_addr && p->ai_addrlen >= sizeof(struct sockaddr_in6)) {
            const struct sockaddr_in6 *sa6 = (const struct sockaddr_in6 *)p->ai_addr;
            inet6_addr_to_ip6addr(ip_2_ip6(&target_addr), &sa6->sin6_addr);
            IP_SET_TYPE_VAL(target_addr, IPADDR_TYPE_V6);
            found = true;
            break;
        }
#endif
    }

    freeaddrinfo(res);
    res = NULL;

    if (!found) {
        diag_printf(print_cb, ctx, "ping: no supported IPv4/IPv6 address for %s", host);
        return ESP_ERR_NOT_SUPPORTED;
    }

    SemaphoreHandle_t done_sem = xSemaphoreCreateBinary();
    if (!done_sem) {
        return ESP_ERR_NO_MEM;
    }

    /* Heap, not stack: if on_ping_end never fires we leak this instead of letting a late
     * callback write into a dead stack frame. */
    net_diag_ping_ctx_t *pctx = (net_diag_ping_ctx_t *)calloc(1, sizeof(*pctx));
    if (!pctx) {
        vSemaphoreDelete(done_sem);
        return ESP_ERR_NO_MEM;
    }
    pctx->print_cb = print_cb;
    pctx->user_ctx = ctx;
    pctx->done_sem = done_sem;

    esp_ping_config_t ping_cfg = ESP_PING_DEFAULT_CONFIG();
    ping_cfg.target_addr = target_addr;
    ping_cfg.count = count;
    ping_cfg.interval_ms = NET_DIAG_PING_INTERVAL_MS;
    ping_cfg.timeout_ms = NET_DIAG_PING_TIMEOUT_MS;

    esp_ping_callbacks_t cbs = {
        .cb_args = pctx,
        .on_ping_success = ping_on_success,
        .on_ping_timeout = ping_on_timeout,
        .on_ping_end = ping_on_end,
    };

    char target_ip[IPADDR_STRLEN_MAX] = {0};
    if (!ipaddr_ntoa_r(&target_addr, target_ip, sizeof(target_ip))) {
        snprintf(target_ip, sizeof(target_ip), "?");
    }
    diag_printf(print_cb, ctx, "PING %s (%s): %" PRIu32 " data bytes",
                host, target_ip, ping_cfg.data_size);

    esp_ping_handle_t ping_hdl = NULL;
    esp_err_t err = esp_ping_new_session(&ping_cfg, &cbs, &ping_hdl);
    if (err != ESP_OK) {
        vSemaphoreDelete(done_sem);
        free(pctx);
        diag_printf(print_cb, ctx, "ping: esp_ping_new_session failed (%s)", esp_err_to_name(err));
        return err;
    }

    err = esp_ping_start(ping_hdl);
    if (err != ESP_OK) {
        (void)esp_ping_delete_session(ping_hdl);
        vSemaphoreDelete(done_sem);
        free(pctx);
        diag_printf(print_cb, ctx, "ping: esp_ping_start failed (%s)", esp_err_to_name(err));
        return err;
    }

    const uint32_t max_wait_ms = (count * (NET_DIAG_PING_INTERVAL_MS + NET_DIAG_PING_TIMEOUT_MS)) + 2000U;
    uint32_t waited_ms = 0U;
    bool finished = false;

    while (waited_ms < max_wait_ms) {
        if (xSemaphoreTake(done_sem, pdMS_TO_TICKS(NET_DIAG_WDT_SLICE_MS)) == pdTRUE) {
            finished = true;
            break;
        }
        (void)esp_task_wdt_reset();
        waited_ms += NET_DIAG_WDT_SLICE_MS;
    }

    if (!finished) {
        (void)esp_ping_stop(ping_hdl);
        /* Wait for on_ping_end (WDT-fed) so delete_session / sem delete never race it. */
        bool ended = false;
        for (uint32_t i = 0U; i < NET_DIAG_PING_STOP_WAIT_SLICES; i++) {
            (void)esp_task_wdt_reset();
            if (xSemaphoreTake(done_sem, pdMS_TO_TICKS(NET_DIAG_WDT_SLICE_MS)) == pdTRUE) {
                ended = true;
                break;
            }
        }
        if (!ended) {
            ESP_LOGW("net_diag", "ping did not report end after stop; leaking session to stay safe");
            return ESP_ERR_TIMEOUT;
        }
    }

    (void)esp_ping_delete_session(ping_hdl);
    vSemaphoreDelete(done_sem);

    uint32_t sent = pctx->sent_count;
    uint32_t recv = pctx->recv_count;
    uint32_t loss_pct = (sent > 0U && recv <= sent) ? (((sent - recv) * 100U) / sent) : 100U;
    uint32_t avg_ms = (pctx->ok_replies > 0U) ? (pctx->sum_rtt_ms / pctx->ok_replies) : 0U;
    free(pctx);

    diag_printf(print_cb, ctx,
                "%" PRIu32 " transmitted, %" PRIu32 " received, %" PRIu32 "%% loss, avg %" PRIu32 " ms",
                sent, recv, loss_pct, avg_ms);

    (void)esp_task_wdt_reset();
    return finished ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t net_diag_lookup(const char *host, net_diag_print_fn print_cb, void *ctx)
{
    if (!host || host[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    bool wdt_sub = (esp_task_wdt_status(NULL) == ESP_OK);
    if (wdt_sub) {
        (void)esp_task_wdt_delete(NULL);
    }
    int gai_err = getaddrinfo(host, NULL, &hints, &res);
    if (wdt_sub) {
        (void)esp_task_wdt_add(NULL);
    }
    if (gai_err != 0 || !res) {
        if (res) {
            freeaddrinfo(res);
        }
#if LWIP_NETDB_HAS_GAI_STRERROR
        diag_printf(print_cb, ctx, "lookup %s failed: %s (err=%d)",
                    host, gai_strerror(gai_err), gai_err);
#else
        diag_printf(print_cb, ctx, "lookup %s failed: err=%d", host, gai_err);
#endif
        return ESP_FAIL;
    }

    diag_printf(print_cb, ctx, "Lookup %s:", host);

    size_t count = 0U;
    for (const struct addrinfo *p = res; p != NULL; p = p->ai_next) {
        if (p->ai_family == AF_INET && p->ai_addr && p->ai_addrlen >= sizeof(struct sockaddr_in)) {
            const struct sockaddr_in *sa4 = (const struct sockaddr_in *)p->ai_addr;
            char buf[INET_ADDRSTRLEN] = {0};
            if (inet_ntop(AF_INET, &sa4->sin_addr, buf, sizeof(buf))) {
                diag_printf(print_cb, ctx, "  IPv4: %s", buf);
                count++;
            }
        }
#if CONFIG_LWIP_IPV6
        else if (p->ai_family == AF_INET6 && p->ai_addr && p->ai_addrlen >= sizeof(struct sockaddr_in6)) {
            const struct sockaddr_in6 *sa6 = (const struct sockaddr_in6 *)p->ai_addr;
            char buf[INET6_ADDRSTRLEN] = {0};
            if (inet_ntop(AF_INET6, &sa6->sin6_addr, buf, sizeof(buf))) {
                diag_printf(print_cb, ctx, "  IPv6: %s", buf);
                count++;
            }
        }
#endif
    }

    freeaddrinfo(res);

    if (count == 0U) {
        diag_printf(print_cb, ctx, "  (no supported IPv4/IPv6 addresses)");
    }

    return ESP_OK;
}

esp_err_t net_diag_print_info(net_diag_print_fn print_cb, void *ctx)
{
    size_t if_count = 0U;

    for (esp_netif_t *netif = esp_netif_next_unsafe(NULL);
         netif != NULL;
         netif = esp_netif_next_unsafe(netif)) {
        if_count++;
        const char *ifkey = esp_netif_get_ifkey(netif);
        const char *desc = esp_netif_get_desc(netif);
        bool up = esp_netif_is_netif_up(netif);

        diag_printf(print_cb, ctx, "Interface %s (%s): %s",
                    ifkey ? ifkey : "?",
                    desc ? desc : "-",
                    up ? "UP" : "DOWN");

        uint8_t mac[6] = {0};
        if (esp_netif_get_mac(netif, mac) == ESP_OK) {
            diag_printf(print_cb, ctx, "  MAC: %02x:%02x:%02x:%02x:%02x:%02x",
                        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        }

        esp_netif_ip_info_t ip_info;
        memset(&ip_info, 0, sizeof(ip_info));
        if (esp_netif_get_ip_info(netif, &ip_info) == ESP_OK) {
            char ip_buf[16] = {0};
            char mask_buf[16] = {0};
            char gw_buf[16] = {0};
            format_esp_ip4(&ip_info.ip, ip_buf, sizeof(ip_buf));
            format_esp_ip4(&ip_info.netmask, mask_buf, sizeof(mask_buf));
            format_esp_ip4(&ip_info.gw, gw_buf, sizeof(gw_buf));
            diag_printf(print_cb, ctx, "  IPv4: %s  mask: %s  gw: %s",
                        ip_buf, mask_buf, gw_buf);
        }

        esp_netif_dns_info_t dns_main;
        esp_netif_dns_info_t dns_backup;
        memset(&dns_main, 0, sizeof(dns_main));
        memset(&dns_backup, 0, sizeof(dns_backup));
        char dns1_buf[IPADDR_STRLEN_MAX] = "-";
        char dns2_buf[IPADDR_STRLEN_MAX] = "-";

        if (esp_netif_get_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns_main) == ESP_OK &&
            !is_esp_ip_unset(&dns_main.ip)) {
            format_esp_ip_addr(&dns_main.ip, dns1_buf, sizeof(dns1_buf));
        }
        if (esp_netif_get_dns_info(netif, ESP_NETIF_DNS_BACKUP, &dns_backup) == ESP_OK &&
            !is_esp_ip_unset(&dns_backup.ip)) {
            format_esp_ip_addr(&dns_backup.ip, dns2_buf, sizeof(dns2_buf));
        }
        diag_printf(print_cb, ctx, "  DNS: primary=%s  backup=%s", dns1_buf, dns2_buf);

#if CONFIG_LWIP_IPV6
        esp_ip6_addr_t ip6_addrs[LWIP_IPV6_NUM_ADDRESSES];
        int ip6_count = esp_netif_get_all_ip6(netif, ip6_addrs);
        for (int i = 0; i < ip6_count; i++) {
            esp_ip6_addr_type_t addr_type = esp_netif_ip6_get_addr_type(&ip6_addrs[i]);
            const char *scope = (addr_type == ESP_IP6_ADDR_IS_LINK_LOCAL) ? "link-local"
                              : (addr_type == ESP_IP6_ADDR_IS_GLOBAL) ? "global"
                              : (addr_type == ESP_IP6_ADDR_IS_UNIQUE_LOCAL) ? "ula"
                              : (addr_type == ESP_IP6_ADDR_IS_SITE_LOCAL) ? "site-local"
                              : "other";
            char ip6_buf[INET6_ADDRSTRLEN] = {0};
            if (inet_ntop(AF_INET6, ip6_addrs[i].addr, ip6_buf, sizeof(ip6_buf))) {
                diag_printf(print_cb, ctx, "  IPv6 (%s): %s", scope, ip6_buf);
            }
        }
#endif

        if (netif == eth_mgr_get_netif() || (ifkey && strncmp(ifkey, "ETH", 3) == 0)) {
            eth_status_t eth_st;
            eth_mgr_get_status(&eth_st);
            if (eth_st.initialized) {
                if (eth_st.link_up) {
                    diag_printf(print_cb, ctx, "  PHY: link UP (%u Mbps, %s duplex)",
                                (unsigned)eth_st.speed_mbps,
                                eth_st.full_duplex ? "full" : "half");
                } else {
                    diag_printf(print_cb, ctx, "  PHY: link DOWN");
                }
            }
        }

#ifdef CONFIG_DKS_ENABLE_WIRELESS
        if (netif == wifi_mgr_get_netif() || (ifkey && strcmp(ifkey, "WIFI_STA_DEF") == 0)) {
            wifi_ap_record_t ap_info;
            memset(&ap_info, 0, sizeof(ap_info));
            if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
                char ssid[33];
                memcpy(ssid, ap_info.ssid, 32U);
                ssid[32] = '\0';
                diag_printf(print_cb, ctx,
                            "  Wi-Fi: SSID=\"%s\" BSSID=%02x:%02x:%02x:%02x:%02x:%02x ch=%u rssi=%d dBm",
                            ssid,
                            ap_info.bssid[0], ap_info.bssid[1], ap_info.bssid[2],
                            ap_info.bssid[3], ap_info.bssid[4], ap_info.bssid[5],
                            (unsigned)ap_info.primary,
                            (int)ap_info.rssi);
            } else {
                diag_printf(print_cb, ctx, "  Wi-Fi: not associated");
            }
        }
#endif
    }

    if (if_count == 0U) {
        diag_printf(print_cb, ctx, "No active network interfaces");
    }

    return ESP_OK;
}

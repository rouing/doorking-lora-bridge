#include "console_internal.h"

static void print_net_usage(void)
{
    write_str(
        "net - Ethernet, DNS, mDNS, syslog, watchdog, and diagnostics\r\n\r\n"
        "USAGE\r\n"
        "  net\r\n"
        "  net dhcp\r\n"
        "  net static <ip> <mask> [gw] [dns]\r\n"
        "  net hostname [name]\r\n"
        "  net mdns [enable|disable|hostname [name]]\r\n"
        "  net dns [status|set <primary> [backup]|dhcp]\r\n"
        "  net info\r\n"
        "  net ping <host> [count]\r\n"
        "  net lookup <host>\r\n"
        "  net test\r\n"
        "  net eth [status|auto|100full|100half|10full|10half]\r\n"
        "  net syslog [status|set <host> [port]|enable|disable]\r\n"
        "  net watchdog [status|enable|disable|timeout <sec>|reset]\r\n\r\n"
        "EXAMPLES\r\n"
        "  net\r\n"
        "  net static 192.168.1.50 255.255.255.0 192.168.1.1\r\n"
        "  net ping 8.8.8.8 4\r\n"
        "  net test\r\n");
}

static void print_ntp_usage(void)
{
    write_str(
        "ntp - Configure SNTP time sync and timezone\r\n\r\n"
        "USAGE\r\n"
        "  ntp\r\n"
        "  ntp status\r\n"
        "  ntp server [host]\r\n"
        "  ntp clear\r\n"
        "  ntp enable\r\n"
        "  ntp disable\r\n"
        "  ntp sync\r\n"
        "  ntp tz [tz]\r\n\r\n"
        "EXAMPLES\r\n"
        "  ntp\r\n"
        "  ntp tz America/Chicago\r\n"
        "  ntp server time.nist.gov\r\n"
        "  ntp sync\r\n");
}

static void print_rtc_usage(void)
{
    write_str(
        "rtc - View or set the system clock\r\n\r\n"
        "USAGE\r\n"
        "  rtc\r\n"
        "  rtc status\r\n"
        "  rtc set <YYYY-MM-DD> <HH:MM:SS>\r\n"
        "  rtc sync\r\n\r\n"
        "EXAMPLES\r\n"
        "  rtc\r\n"
        "  rtc set 2026-12-15 14:30:00\r\n"
        "  rtc sync\r\n");
}

static void print_server_usage(void)
{
    write_str(
        "server - View or configure the cloud WebSocket server host\r\n\r\n"
        "USAGE\r\n"
        "  server\r\n"
        "  server set <host[:443]>\r\n"
        "  server clear\r\n\r\n"
        "EXAMPLES\r\n"
        "  server\r\n"
        "  server set gate.example.com\r\n"
        "  server clear\r\n");
    snprintf(s_out_buf, sizeof(s_out_buf), "The bridge connects to wss://<host>%s.\r\n", BRIDGE_DEFAULT_PATH);
    write_str(s_out_buf);
}


#ifdef CONFIG_DKS_ENABLE_WIRELESS
static void print_wifi_usage(void)
{
    write_str(
        "wifi - Configure Wi-Fi and 802.1X EAP credentials\r\n\r\n"
        "USAGE\r\n"
        "  wifi\r\n"
        "  wifi setup\r\n"
        "  wifi off\r\n"
        "  wifi eap\r\n"
        "  wifi eap set <peap|ttls> <ssid> <user> [identity]\r\n"
        "  wifi eap clear\r\n\r\n"
        "EXAMPLES\r\n"
        "  wifi\r\n"
        "  wifi setup\r\n"
        "  wifi eap set peap CorpNet alice\r\n"
        "  wifi off\r\n");
}

#endif

/* ---------------- net (incl. net dns) ---------------- */

typedef struct {
    const char *ip;
    const char *mask;
    const char *gw;
    const char *dns;
} net_static_ctx_t;

typedef struct {
    const char *primary;
    const char *backup;
} net_dns_ctx_t;

static esp_err_t mut_net_dhcp(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->eth_use_static = false;
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_static(bridge_config_t *cfg, void *ctx)
{
    const net_static_ctx_t *ns = (const net_static_ctx_t *)ctx;
    if (strlen(ns->ip) >= sizeof(cfg->eth_ip) ||
        strlen(ns->mask) >= sizeof(cfg->eth_netmask) ||
        (ns->gw && strlen(ns->gw) >= sizeof(cfg->eth_gateway)) ||
        (ns->dns && strlen(ns->dns) >= sizeof(cfg->eth_dns))) {
        return ESP_ERR_INVALID_SIZE;
    }
    cfg->eth_use_static = true;
    strlcpy(cfg->eth_ip, ns->ip, sizeof(cfg->eth_ip));
    strlcpy(cfg->eth_netmask, ns->mask, sizeof(cfg->eth_netmask));
    if (ns->gw) {
        strlcpy(cfg->eth_gateway, ns->gw, sizeof(cfg->eth_gateway));
    } else {
        cfg->eth_gateway[0] = '\0';
    }
    if (ns->dns) {
        strlcpy(cfg->eth_dns, ns->dns, sizeof(cfg->eth_dns));
    } else {
        cfg->eth_dns[0] = '\0';
    }
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_hostname(bridge_config_t *cfg, void *ctx)
{
    const char *name = (const char *)ctx;
    if (strlen(name) >= sizeof(cfg->hostname)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(cfg->hostname, name, sizeof(cfg->hostname));
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_mdns_hostname(bridge_config_t *cfg, void *ctx)
{
    const char *name = (const char *)ctx;
    if (strlen(name) >= sizeof(cfg->mdns_hostname)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (!dks_hostname_valid(name)) {
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(cfg->mdns_hostname, name, sizeof(cfg->mdns_hostname));
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_mdns_enable(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->mdns_enabled = true;
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_mdns_disable(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->mdns_enabled = false;
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_dns_set(bridge_config_t *cfg, void *ctx)
{
    const net_dns_ctx_t *dc = (const net_dns_ctx_t *)ctx;
    if (!dc || !dc->primary || !dks_ipv4_parse(dc->primary, NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (dc->backup && dc->backup[0] != '\0' && !dks_ipv4_parse(dc->backup, NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(cfg->dns_primary, dc->primary, sizeof(cfg->dns_primary));
    if (dc->backup && dc->backup[0] != '\0') {
        strlcpy(cfg->dns_backup, dc->backup, sizeof(cfg->dns_backup));
    } else {
        cfg->dns_backup[0] = '\0';
    }
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_net_dns_clear(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->dns_primary[0] = '\0';
    cfg->dns_backup[0] = '\0';
    return ESP_OK;
}

static void format_netif_dns(esp_netif_t *netif, esp_netif_dns_type_t type, char *out, size_t cap)
{
    strlcpy(out, "-", cap);
    if (!netif) {
        return;
    }
    esp_netif_dns_info_t info = {0};
    if (esp_netif_get_dns_info(netif, type, &info) == ESP_OK &&
        info.ip.type == ESP_IPADDR_TYPE_V4 &&
        info.ip.u_addr.ip4.addr != 0U) {
        esp_ip4addr_ntoa(&info.ip.u_addr.ip4, out, (int)cap);
    }
}

static void cmd_net_dns_show(void)
{
    bridge_config_t cfg;
    console_get_effective_cfg(&cfg);

    char eth_d1[16], eth_d2[16];
    format_netif_dns(eth_mgr_get_netif(), ESP_NETIF_DNS_MAIN, eth_d1, sizeof(eth_d1));
    format_netif_dns(eth_mgr_get_netif(), ESP_NETIF_DNS_BACKUP, eth_d2, sizeof(eth_d2));

    int pos = snprintf(s_out_buf, sizeof(s_out_buf),
                       "DNS Mode:    %s\r\n"
                       "Configured:  primary=%s, backup=%s\r\n"
                       "ETH Active:  primary=%s, backup=%s\r\n",
                       cfg.dns_primary[0] ? "manual" : "dhcp",
                       cfg.dns_primary[0] ? cfg.dns_primary : "-",
                       cfg.dns_backup[0] ? cfg.dns_backup : "-",
                       eth_d1, eth_d2);

    esp_netif_t *wn = wifi_mgr_get_netif();
    if (wn && pos > 0 && (size_t)pos < sizeof(s_out_buf)) {
        char wifi_d1[16], wifi_d2[16];
        format_netif_dns(wn, ESP_NETIF_DNS_MAIN, wifi_d1, sizeof(wifi_d1));
        format_netif_dns(wn, ESP_NETIF_DNS_BACKUP, wifi_d2, sizeof(wifi_d2));
        snprintf(s_out_buf + pos, sizeof(s_out_buf) - (size_t)pos,
                 "WiFi Active: primary=%s, backup=%s\r\n",
                 wifi_d1, wifi_d2);
    }

    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

/* ---------------- net diagnostics / eth / syslog / watchdog ---------------- */

static void net_diag_line_cb(const char *line, void *ctx)
{
    (void)ctx;
    write_str(line);
    write_str("\r\n");
}

static esp_err_t mut_eth_phy(bridge_config_t *cfg, void *ctx)
{
    cfg->eth_phy_mode = *(const uint8_t *)ctx;
    return ESP_OK;
}

static const char *const k_eth_phy_names[] = { "auto", "100full", "100half", "10full", "10half" };

static void cmd_net_eth_status(void)
{
    bridge_config_t cfg;
    eth_status_t eth;
    console_get_effective_cfg(&cfg);
    eth_mgr_get_status(&eth);
    uint8_t mode = (cfg.eth_phy_mode <= 4U) ? cfg.eth_phy_mode : 0U;
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Configured PHY mode: %s\r\n"
             "Link:                %s (%u Mbps %s duplex)\r\n",
             k_eth_phy_names[mode],
             eth.link_up ? "up" : "down",
             (unsigned)eth.speed_mbps,
             eth.full_duplex ? "full" : "half");
    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

static int cmd_net_eth(const char *arg)
{
    if (arg == NULL || strcasecmp(arg, "status") == 0) {
        cmd_net_eth_status();
        return 0;
    }
    uint8_t mode = 0xFFU;
    for (uint8_t i = 0; i < (uint8_t)(sizeof(k_eth_phy_names) / sizeof(k_eth_phy_names[0])); i++) {
        if (strcasecmp(arg, k_eth_phy_names[i]) == 0) {
            mode = i;
            break;
        }
    }
    if (mode == 0xFFU) {
        print_net_usage();
        return 1;
    }
    if (!stage_config_mutation(mut_eth_phy, &mode, false,
                               "config_save_failed", "Failed to stage Ethernet PHY mode.")) {
        return 1;
    }
    write_str("Applying PHY mode (link will restart)...\r\n");
    esp_err_t err = eth_mgr_set_phy_mode(mode);
    if (err != ESP_OK) {
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "error: phy_apply_failed: %s (staged; applies on next boot after save)\r\n",
                 esp_err_to_name(err));
        write_str(s_out_buf);
        console_print_save_reminder();
        return 1;
    }
    snprintf(s_out_buf, sizeof(s_out_buf), "Ethernet PHY mode: %s (staged)\r\n", k_eth_phy_names[mode]);
    write_str(s_out_buf);
    console_print_save_reminder();
    return 0;
}

typedef struct {
    bool set_enabled;
    bool enabled;
    const char *host;
    uint16_t port;
} net_syslog_ctx_t;

static esp_err_t mut_net_syslog(bridge_config_t *cfg, void *ctx)
{
    const net_syslog_ctx_t *c = (const net_syslog_ctx_t *)ctx;
    if (c->host != NULL) {
        if (strlen(c->host) >= sizeof(cfg->syslog_host)) {
            return ESP_ERR_INVALID_SIZE;
        }
        strlcpy(cfg->syslog_host, c->host, sizeof(cfg->syslog_host));
        cfg->syslog_port = c->port;
    }
    if (c->set_enabled) {
        cfg->syslog_enabled = c->enabled;
    }
    return ESP_OK;
}

static void cmd_net_syslog_status(void)
{
    bridge_config_t cfg;
    syslog_sink_status_t st;
    console_get_effective_cfg(&cfg);
    syslog_sink_get_status(&st);
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Syslog:   %s\r\n"
             "Target:   %s:%u (UDP)\r\n"
             "Sent:     %" PRIu32 "\r\n"
             "Dropped:  %" PRIu32 "\r\n"
             "Errors:   %" PRIu32 "\r\n",
             cfg.syslog_enabled ? "enabled" : "disabled",
             cfg.syslog_host[0] ? cfg.syslog_host : "(none)",
             (unsigned)cfg.syslog_port,
             st.sent, st.dropped, st.errors);
    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

static int net_syslog_apply(const net_syslog_ctx_t *ctx)
{
    if (!stage_config_mutation(mut_net_syslog, (void *)ctx, false,
                               "invalid_syslog", "Failed to stage syslog settings (host required to enable).")) {
        return 1;
    }
    bridge_config_t cfg;
    console_get_effective_cfg(&cfg);
    syslog_sink_configure(cfg.syslog_enabled, cfg.syslog_host, cfg.syslog_port, cfg.hostname);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    cmd_net_syslog_status();
    console_print_save_reminder();
    return 0;
}

static int cmd_net_syslog(const char *a1, const char *a2, const char *a3)
{
    if (a1 == NULL || (strcasecmp(a1, "status") == 0 && a2 == NULL)) {
        cmd_net_syslog_status();
        return 0;
    }
    if (strcasecmp(a1, "set") == 0) {
        if (a2 == NULL) {
            print_net_usage();
            return 1;
        }
        unsigned long port = 514UL;
        if (a3 != NULL) {
            char *end = NULL;
            port = strtoul(a3, &end, 10);
            if (end == a3 || *end != '\0' || port == 0UL || port > 65535UL) {
                write_str("error: invalid_args: port must be 1-65535\r\n");
                return 1;
            }
        }
        if (!dks_hostname_valid(a2) && !dks_ipv4_parse(a2, NULL)) {
            write_str("error: invalid_args: invalid syslog host\r\n");
            return 1;
        }
        net_syslog_ctx_t ctx = { .set_enabled = false, .enabled = false, .host = a2, .port = (uint16_t)port };
        return net_syslog_apply(&ctx);
    }
    if ((strcasecmp(a1, "enable") == 0 || strcasecmp(a1, "disable") == 0) && a2 == NULL) {
        net_syslog_ctx_t ctx = { .set_enabled = true, .enabled = (strcasecmp(a1, "enable") == 0),
                                 .host = NULL, .port = 0 };
        return net_syslog_apply(&ctx);
    }
    print_net_usage();
    return 1;
}

typedef struct {
    bool enabled;
    uint32_t timeout_s;
} net_wdt_ctx_t;

static esp_err_t mut_net_wdt(bridge_config_t *cfg, void *ctx)
{
    const net_wdt_ctx_t *c = (const net_wdt_ctx_t *)ctx;
    cfg->net_wdt_enabled = c->enabled;
    cfg->net_wdt_timeout_s = c->timeout_s;
    return ESP_OK;
}

static void cmd_net_wdt_status(void)
{
    net_watchdog_status_t st;
    net_watchdog_get_status(&st);
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Net watchdog: %s\r\n"
             "Timeout:      %" PRIu32 " s\r\n"
             "Unhealthy:    %s (%" PRIu32 " s)\r\n"
             "Auto-reboots: %u/%u%s\r\n",
             st.enabled ? "enabled" : "disabled",
             st.timeout_s,
             st.unhealthy ? "yes" : "no", st.unhealthy_s,
             (unsigned)st.reboots, (unsigned)st.max_reboots,
             st.tripped_capped ? " (capped; run 'net watchdog reset')" : "");
    write_str(s_out_buf);
}

static int net_wdt_apply(bool enabled, uint32_t timeout_s)
{
    net_wdt_ctx_t ctx = { .enabled = enabled, .timeout_s = timeout_s };
    if (!stage_config_mutation(mut_net_wdt, &ctx, false,
                               "config_save_failed", "Failed to stage network watchdog settings.")) {
        return 1;
    }
    net_watchdog_configure(enabled, timeout_s);
    cmd_net_wdt_status();
    console_print_save_reminder();
    return 0;
}

static int cmd_net_watchdog(const char *a1, const char *a2)
{
    if (a1 == NULL || (strcasecmp(a1, "status") == 0 && a2 == NULL)) {
        cmd_net_wdt_status();
        return 0;
    }
    bridge_config_t cfg;
    console_get_effective_cfg(&cfg);
    uint32_t cur_s = (cfg.net_wdt_timeout_s != 0U) ? cfg.net_wdt_timeout_s : NET_WDT_DEFAULT_TIMEOUT_S;
    bool cur_en = cfg.net_wdt_enabled;
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    if ((strcasecmp(a1, "enable") == 0 || strcasecmp(a1, "disable") == 0) && a2 == NULL) {
        return net_wdt_apply(strcasecmp(a1, "enable") == 0, cur_s);
    }
    if (strcasecmp(a1, "timeout") == 0) {
        char *end = NULL;
        unsigned long v = (a2 != NULL) ? strtoul(a2, &end, 10) : 0UL;
        if (a2 == NULL || end == a2 || *end != '\0' ||
            v < NET_WDT_MIN_TIMEOUT_S || v > NET_WDT_MAX_TIMEOUT_S) {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "error: invalid_args: usage: net watchdog timeout <%u-%u seconds>\r\n",
                     (unsigned)NET_WDT_MIN_TIMEOUT_S, (unsigned)NET_WDT_MAX_TIMEOUT_S);
            write_str(s_out_buf);
            return 1;
        }
        return net_wdt_apply(cur_en, (uint32_t)v);
    }
    if (strcasecmp(a1, "reset") == 0 && a2 == NULL) {
        net_watchdog_reset_counter();
        write_str("Network watchdog reboot counter and unhealthy timer cleared.\r\n");
        return 0;
    }
    print_net_usage();
    return 1;
}

static const char *net_test_cert_flag_str(int flags, char *buf, size_t cap)
{
    if (!buf || cap == 0U) {
        return "";
    }
    /* mbedTLS X509 verify flag bit values (stable across mbedTLS 2.x-4.x). */
    static const struct { int bit; const char *name; } k_flags[] = {
        { 0x01, "expired" }, { 0x02, "revoked" }, { 0x04, "hostname_mismatch" },
        { 0x08, "untrusted_issuer" }, { 0x10, "crl_not_trusted" }, { 0x20, "crl_expired" },
        { 0x200, "not_yet_valid" },
    };
    buf[0] = '\0';
    for (size_t i = 0; i < sizeof(k_flags) / sizeof(k_flags[0]); i++) {
        if ((flags & k_flags[i].bit) != 0) {
            size_t used = strlen(buf);
            if (used + 1U >= cap) {
                break;
            }
            snprintf(buf + used, cap - used, "%s%s", used ? "," : "", k_flags[i].name);
        }
    }
    if (buf[0] == '\0') {
        strlcpy(buf, "none", cap);
    }
    return buf;
}

static int cmd_net_test(void)
{
    bridge_config_t cfg;
    console_get_effective_cfg(&cfg);
    dks_wss_url_t url;
    bool valid_host = dks_url_parse_host(cfg.server_host, &url);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    if (!valid_host) {
        write_str("error: no_server: configure a valid server host first (server set <host>)\r\n");
        return 1;
    }
    const uint16_t port = url.port;

    /* 1) DNS */
    int64_t t0 = esp_timer_get_time();
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM };
    struct addrinfo *res = NULL;
    int gai = getaddrinfo(url.host, NULL, &hints, &res);
    uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000LL);
    if (gai != 0 || res == NULL) {
        snprintf(s_out_buf, sizeof(s_out_buf), "DNS  %s: FAIL (getaddrinfo error %d, %" PRIu32 " ms)\r\n",
                 url.host, gai, ms);
        write_str(s_out_buf);
        if (res != NULL) {
            freeaddrinfo(res);
        }
        return 1;
    }
    char ipstr[48] = "?";
    if (res->ai_family == AF_INET) {
        (void)inet_ntop(AF_INET, &((struct sockaddr_in *)res->ai_addr)->sin_addr, ipstr, sizeof(ipstr));
    } else if (res->ai_family == AF_INET6) {
        (void)inet_ntop(AF_INET6, &((struct sockaddr_in6 *)res->ai_addr)->sin6_addr, ipstr, sizeof(ipstr));
    }
    snprintf(s_out_buf, sizeof(s_out_buf), "DNS  %s -> %s: OK (%" PRIu32 " ms)\r\n", url.host, ipstr, ms);
    write_str(s_out_buf);

    /* 2) TCP connect (non-blocking + select, 5 s) */
    int rc = -1;
    int err_no = 0;
    t0 = esp_timer_get_time();
    int fd = socket(res->ai_family, SOCK_STREAM, 0);
    if (fd < 0) {
        err_no = errno;
    } else {
        if (res->ai_family == AF_INET) {
            ((struct sockaddr_in *)res->ai_addr)->sin_port = htons(port);
        } else {
            ((struct sockaddr_in6 *)res->ai_addr)->sin6_port = htons(port);
        }
        int fl = fcntl(fd, F_GETFL, 0);
        (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        rc = connect(fd, res->ai_addr, res->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            fd_set wset;
            FD_ZERO(&wset);
            FD_SET(fd, &wset);
            struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
            (void)esp_task_wdt_reset();
            int sel = select(fd + 1, NULL, &wset, NULL, &tv);
            if (sel <= 0) {
                err_no = (sel == 0) ? ETIMEDOUT : errno;
                rc = -1;
            } else {
                int so_err = 0;
                socklen_t sl = sizeof(so_err);
                (void)getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &sl);
                err_no = so_err;
                rc = (so_err == 0) ? 0 : -1;
            }
        } else if (rc != 0) {
            err_no = errno;
        }
        close(fd);
    }
    freeaddrinfo(res);
    ms = (uint32_t)((esp_timer_get_time() - t0) / 1000LL);
    if (rc != 0) {
        snprintf(s_out_buf, sizeof(s_out_buf), "TCP  %s:%u: FAIL (%s, errno %d, %" PRIu32 " ms)\r\n",
                 ipstr, (unsigned)port, strerror(err_no), err_no, ms);
        write_str(s_out_buf);
        return 1;
    }
    snprintf(s_out_buf, sizeof(s_out_buf), "TCP  %s:%u: OK (%" PRIu32 " ms)\r\n", ipstr, (unsigned)port, ms);
    write_str(s_out_buf);

    /* 3) TLS handshake with the bridge's pinned-time-aware cert verifier */
    esp_tls_cfg_t tls_cfg = {
        .crt_bundle_attach = dks_crt_bundle_attach,
        .timeout_ms = 8000,
    };
    esp_tls_t *tls = esp_tls_init();
    if (tls == NULL) {
        write_str("TLS  FAIL (out of memory)\r\n");
        return 1;
    }
    (void)esp_task_wdt_reset();
    t0 = esp_timer_get_time();
    int tr = esp_tls_conn_new_sync(url.host, (int)strlen(url.host), (int)port, &tls_cfg, tls);
    ms = (uint32_t)((esp_timer_get_time() - t0) / 1000LL);
    int rc_ret = 0;
    if (tr == 1) {
        snprintf(s_out_buf, sizeof(s_out_buf), "TLS  %s: OK handshake (%" PRIu32 " ms)\r\n", url.host, ms);
        write_str(s_out_buf);
    } else {
        int tls_code = 0;
        int tls_flags = 0;
        esp_err_t last = ESP_FAIL;
        esp_tls_error_handle_t eh = NULL;
        if (esp_tls_get_error_handle(tls, &eh) == ESP_OK && eh != NULL) {
            last = esp_tls_get_and_clear_last_error(eh, &tls_code, &tls_flags);
        }
        char flag_buf[96];
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "TLS  %s: FAIL (%s, tls_code=-0x%04X, cert_flags=0x%X [%s], %" PRIu32 " ms)\r\n",
                 url.host, esp_err_to_name(last),
                 (unsigned)(tls_code < 0 ? -tls_code : tls_code), (unsigned)tls_flags,
                 net_test_cert_flag_str(tls_flags, flag_buf, sizeof(flag_buf)), ms);
        write_str(s_out_buf);
        if ((tls_flags & 0x200) != 0 || (tls_flags & 0x01) != 0) {
            write_str("hint: certificate date check failed; verify 'rtc status' / 'ntp sync'.\r\n");
        }
        rc_ret = 1;
    }
    (void)esp_tls_conn_destroy(tls);
    return rc_ret;
}

static struct {
    struct arg_str *sub;
    struct arg_str *a1;
    struct arg_str *a2;
    struct arg_str *a3;
    struct arg_str *a4;
    struct arg_end *end;
} s_net_args;

static int cmd_net_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_net_usage();
        return 0;
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_net_args);
    if (nerrors != 0) {
        print_net_usage();
        return 1;
    }

    if (s_net_args.sub->count == 0) {
        (void)net_diag_print_info(net_diag_line_cb, NULL);
        return 0;
    }

    const char *sub = s_net_args.sub->sval[0];
    if (strcasecmp(sub, "dhcp") == 0) {
        if (s_net_args.a1->count > 0) {
            print_net_usage();
            return 1;
        }
        if (!stage_config_mutation(mut_net_dhcp, NULL, true, "config_save_failed",
                                   "Failed to stage DHCP configuration.")) {
            return 1;
        }
        write_str("Staged Ethernet mode: DHCP (restart required on save).\r\n");
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "static") == 0) {
        if (s_net_args.a1->count == 0 || s_net_args.a2->count == 0) {
            print_net_usage();
            return 1;
        }
        const char *ip = s_net_args.a1->sval[0];
        const char *mask = s_net_args.a2->sval[0];
        const char *gw = (s_net_args.a3->count > 0) ? s_net_args.a3->sval[0] : NULL;
        const char *dns = (s_net_args.a4->count > 0) ? s_net_args.a4->sval[0] : NULL;
        if (!dks_ipv4_parse(ip, NULL) || !dks_ipv4_parse(mask, NULL) ||
            (gw && !dks_ipv4_parse(gw, NULL)) || (dns && !dks_ipv4_parse(dns, NULL))) {
            write_str("error: invalid_args: invalid IPv4 address\r\n");
            return 1;
        }
        net_static_ctx_t ctx = { .ip = ip, .mask = mask, .gw = gw, .dns = dns };
        if (!stage_config_mutation(mut_net_static, &ctx, true, "invalid_config",
                                   "Invalid static IPv4 configuration.")) {
            return 1;
        }
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Staged static IPv4: %s/%s (restart required on save).\r\n", ip, mask);
        write_str(s_out_buf);
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "hostname") == 0) {
        if (s_net_args.a2->count > 0) {
            print_net_usage();
            return 1;
        }
        if (s_net_args.a1->count == 0) {
            bridge_config_t cfg;
            console_get_effective_cfg(&cfg);
            snprintf(s_out_buf, sizeof(s_out_buf), "hostname: %s\r\n", cfg.hostname);
            write_str(s_out_buf);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            return 0;
        }
        const char *name = s_net_args.a1->sval[0];
        if (!stage_config_mutation(mut_net_hostname, (void *)name, true,
                                   "invalid_hostname", "Invalid hostname.")) {
            return 1;
        }
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Staged hostname: %s (restart required on save).\r\n", name);
        write_str(s_out_buf);
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "mdns") == 0) {
        if (s_net_args.a1->count == 0) {
            bridge_config_t cfg;
            console_get_effective_cfg(&cfg);
            const char *eff = cfg.mdns_hostname[0] ? cfg.mdns_hostname : cfg.hostname;
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "mDNS: %s (%s%s)\r\n",
                     cfg.mdns_enabled ? "enabled" : "disabled",
                     eff,
                     cfg.mdns_hostname[0] ? "" : " (inherits net hostname)");
            write_str(s_out_buf);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            return 0;
        }
        if (s_net_args.a3->count > 0) {
            print_net_usage();
            return 1;
        }
        const char *m = s_net_args.a1->sval[0];
        if (strcasecmp(m, "enable") == 0 && s_net_args.a2->count == 0) {
            if (!stage_config_mutation(mut_net_mdns_enable, NULL, true, "config_save_failed",
                                       "Failed to stage mDNS configuration.")) {
                return 1;
            }
            write_str("Staged mDNS: enabled (restart required on save).\r\n");
            console_print_save_reminder();
            return 0;
        }
        if (strcasecmp(m, "disable") == 0 && s_net_args.a2->count == 0) {
            if (!stage_config_mutation(mut_net_mdns_disable, NULL, true, "config_save_failed",
                                       "Failed to stage mDNS configuration.")) {
                return 1;
            }
            write_str("Staged mDNS: disabled (restart required on save).\r\n");
            console_print_save_reminder();
            return 0;
        }
        if (strcasecmp(m, "hostname") == 0) {
            if (s_net_args.a2->count == 0) {
                bridge_config_t cfg;
                console_get_effective_cfg(&cfg);
                const char *eff = cfg.mdns_hostname[0] ? cfg.mdns_hostname : cfg.hostname;
                snprintf(s_out_buf, sizeof(s_out_buf),
                         "mDNS: %s (%s%s)\r\n",
                         cfg.mdns_enabled ? "enabled" : "disabled",
                         eff,
                         cfg.mdns_hostname[0] ? "" : " (inherits net hostname)");
                write_str(s_out_buf);
                mbedtls_platform_zeroize(&cfg, sizeof(cfg));
                return 0;
            }
            const char *mname = s_net_args.a2->sval[0];
            if (!stage_config_mutation(mut_net_mdns_hostname, (void *)mname, true,
                                       "invalid_hostname", "Invalid mDNS hostname.")) {
                return 1;
            }
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "Staged mDNS hostname: %s (restart required on save).\r\n", mname);
            write_str(s_out_buf);
            console_print_save_reminder();
            return 0;
        }
        print_net_usage();
        return 1;
    }

    if (strcasecmp(sub, "dns") == 0) {
        if (s_net_args.a1->count == 0 ||
            (strcasecmp(s_net_args.a1->sval[0], "status") == 0 && s_net_args.a2->count == 0)) {
            cmd_net_dns_show();
            return 0;
        }
        const char *dsub = s_net_args.a1->sval[0];
        if (strcasecmp(dsub, "set") == 0) {
            if (s_net_args.a2->count == 0 || s_net_args.a4->count > 0) {
                print_net_usage();
                return 1;
            }
            const char *p = s_net_args.a2->sval[0];
            const char *b = (s_net_args.a3->count > 0) ? s_net_args.a3->sval[0] : "";
            if (!dks_ipv4_parse(p, NULL) || (b[0] != '\0' && !dks_ipv4_parse(b, NULL))) {
                write_str("error: invalid_args: invalid DNS IPv4 address\r\n");
                return 1;
            }
            net_dns_ctx_t dctx = { .primary = p, .backup = b };
            if (!stage_config_mutation(mut_net_dns_set, &dctx, false,
                                       "invalid_dns", "Failed to stage DNS override.")) {
                return 1;
            }
            bridge_config_t cfg;
            console_get_effective_cfg(&cfg);
            eth_mgr_apply_dns(&cfg);
            wifi_mgr_apply_dns(&cfg);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "DNS override applied (staged): primary=%s%s%s\r\n",
                     p, b[0] ? ", backup=" : "", b);
            write_str(s_out_buf);
            console_print_save_reminder();
            return 0;
        }
        if (strcasecmp(dsub, "dhcp") == 0 || strcasecmp(dsub, "clear") == 0) {
            if (s_net_args.a2->count > 0) {
                print_net_usage();
                return 1;
            }
            if (!stage_config_mutation(mut_net_dns_clear, NULL, false,
                                       "config_save_failed", "Failed to stage DNS clear.")) {
                return 1;
            }
            bridge_config_t cfg;
            console_get_effective_cfg(&cfg);
            eth_mgr_apply_dns(&cfg);
            wifi_mgr_apply_dns(&cfg);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            write_str("DNS override cleared (staged).\r\n");
            console_print_save_reminder();
            return 0;
        }
        print_net_usage();
        return 1;
    }

    const char *a1 = (s_net_args.a1->count > 0) ? s_net_args.a1->sval[0] : NULL;
    const char *a2 = (s_net_args.a2->count > 0) ? s_net_args.a2->sval[0] : NULL;
    const char *a3 = (s_net_args.a3->count > 0) ? s_net_args.a3->sval[0] : NULL;

    if (strcasecmp(sub, "info") == 0 && a1 == NULL) {
        (void)net_diag_print_info(net_diag_line_cb, NULL);
        return 0;
    }
    if (strcasecmp(sub, "ping") == 0) {
        uint32_t count = 0;
        if (a1 == NULL || a3 != NULL) {
            print_net_usage();
            return 1;
        }
        if (a2 != NULL) {
            char *end = NULL;
            unsigned long v = strtoul(a2, &end, 10);
            if (end == a2 || *end != '\0' || v == 0UL || v > 20UL) {
                write_str("error: invalid_args: count must be 1-20\r\n");
                return 1;
            }
            count = (uint32_t)v;
        }
        esp_err_t err = net_diag_ping(a1, count, net_diag_line_cb, NULL);
        return (err == ESP_OK) ? 0 : 1;
    }
    if (strcasecmp(sub, "lookup") == 0) {
        if (a1 == NULL || a2 != NULL) {
            print_net_usage();
            return 1;
        }
        return (net_diag_lookup(a1, net_diag_line_cb, NULL) == ESP_OK) ? 0 : 1;
    }
    if (strcasecmp(sub, "test") == 0 && a1 == NULL) {
        return cmd_net_test();
    }
    if (strcasecmp(sub, "eth") == 0 && a2 == NULL) {
        return cmd_net_eth(a1);
    }
    if (strcasecmp(sub, "syslog") == 0) {
        return cmd_net_syslog(a1, a2, a3);
    }
    if (strcasecmp(sub, "watchdog") == 0) {
        return cmd_net_watchdog(a1, a2);
    }

    static const char *const k_net_subs[] = {
        "dhcp", "static", "hostname", "mdns", "dns", "info",
        "ping", "lookup", "test", "eth", "syslog", "watchdog",
    };
    print_unknown_subcmd("net", sub, k_net_subs, sizeof(k_net_subs) / sizeof(k_net_subs[0]));
    return 1;
}

/* ---------------- server ---------------- */

static esp_err_t mut_server_set(bridge_config_t *cfg, void *ctx)
{
    const char *host = (const char *)ctx;
    if (!config_store_is_host_allowed(host)) {
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(cfg->server_host, host, sizeof(cfg->server_host));
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_server_clear(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->server_host[0] = '\0';
    if (config_store_is_host_allowed(CONFIG_DKS_DEFAULT_SERVER_HOST)) {
        strlcpy(cfg->server_host, CONFIG_DKS_DEFAULT_SERVER_HOST, sizeof(cfg->server_host));
    }
    return ESP_OK;
}

static struct {
    struct arg_str *sub;
    struct arg_str *host;
    struct arg_end *end;
} s_server_args;

static int cmd_server_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_server_usage();
        return 0;
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_server_args);
    if (nerrors != 0) {
        print_server_usage();
        return 1;
    }

    if (s_server_args.sub->count == 0) {
        bridge_config_t cfg;
        console_get_effective_cfg(&cfg);
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Server host: %s\r\nStage:       %s\r\nState:       %s\r\n",
                 cfg.server_host[0] ? cfg.server_host : "(not configured)",
                 ws_bridge_get_server_stage(),
                 ws_bridge_get_server_state());
        write_str(s_out_buf);
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        return 0;
    }

    const char *sub = s_server_args.sub->sval[0];
    if (strcasecmp(sub, "set") == 0) {
        if (s_server_args.host->count == 0) {
            print_server_usage();
            return 1;
        }
        const char *host = s_server_args.host->sval[0];
        if (!stage_config_mutation(mut_server_set, (void *)host, true,
                                   "invalid_server_host", "Enter a host with optional :443, without a scheme or path.")) {
            return 1;
        }
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Staged server host: %s (restart required on save).\r\n", host);
        write_str(s_out_buf);
        console_print_save_reminder();
        return 0;
    }
    if (strcasecmp(sub, "clear") == 0) {
        if (s_server_args.host->count > 0) {
            print_server_usage();
            return 1;
        }
        if (!stage_config_mutation(mut_server_clear, NULL, true,
                                   "config_save_failed", "Failed to clear staged server host.")) {
            return 1;
        }
        write_str("Staged server host: cleared to default (restart required on save).\r\n");
        console_print_save_reminder();
        return 0;
    }

    static const char *const k_server_subs[] = { "set", "clear" };
    print_unknown_subcmd("server", sub, k_server_subs, sizeof(k_server_subs) / sizeof(k_server_subs[0]));
    return 1;
}

/* ---------------- ntp ---------------- */

static esp_err_t mut_ntp_server(bridge_config_t *cfg, void *ctx)
{
    const char *srv = (const char *)ctx;
    if (strlen(srv) >= sizeof(cfg->ntp_server)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(cfg->ntp_server, srv, sizeof(cfg->ntp_server));
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_ntp_enable(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->ntp_enabled = true;
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_ntp_disable(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->ntp_enabled = false;
    cfg->configured = true;
    return ESP_OK;
}

static esp_err_t mut_ntp_tz(bridge_config_t *cfg, void *ctx)
{
    const char *posix_tz = (const char *)ctx;
    if (!posix_tz || strlen(posix_tz) >= sizeof(cfg->timezone)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(cfg->timezone, posix_tz, sizeof(cfg->timezone));
    cfg->configured = true;
    return ESP_OK;
}

static void cmd_ntp_status(void)
{
    bridge_config_t cfg;
    clock_trust_ntp_status_t st;
    console_get_effective_cfg(&cfg);
    clock_trust_get_ntp_status(&st);

    char utc_buf[36];
    char local_buf[48];
    format_utc_time(st.now_epoch, utc_buf, sizeof(utc_buf));
    format_local_time(st.now_epoch, local_buf, sizeof(local_buf));

    char sync_detail[64];
    if (st.synced) {
        int64_t up_s = esp_timer_get_time() / 1000000LL;
        int64_t ago_s = (up_s >= st.last_sync_uptime_s) ? (up_s - st.last_sync_uptime_s) : 0;
        snprintf(sync_detail, sizeof(sync_detail),
                 "yes (count=%" PRIu32 ", %" PRId64 "s ago)",
                 st.sync_count, ago_s);
    } else {
        snprintf(sync_detail, sizeof(sync_detail), "no (count=%" PRIu32 ")", st.sync_count);
    }

    snprintf(s_out_buf, sizeof(s_out_buf),
             "Enabled:    %s\r\n"
             "Synced:     %s\r\n"
             "Server:     %s\r\n"
             "Active[0]:  %s\r\n"
             "Active[1]:  %s\r\n"
             "Timezone:   %s\r\n"
             "Local Time: %s\r\n"
             "UTC Time:   %s (epoch=%" PRId64 ")\r\n"
             "Floor:      %" PRId64 "\r\n",
             st.enabled ? "yes" : "no",
             sync_detail,
             st.configured_server,
             st.active_servers[0][0] ? st.active_servers[0] : "(none)",
             st.active_servers[1][0] ? st.active_servers[1] : "(none)",
             cfg.timezone[0] ? cfg.timezone : "UTC0",
             local_buf,
             utc_buf,
             st.now_epoch,
             st.floor_epoch);
    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

static struct {
    struct arg_str *sub;
    struct arg_str *arg;
    struct arg_end *end;
} s_ntp_args;

static int cmd_ntp_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_ntp_usage();
        return 0;
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_ntp_args);
    if (nerrors != 0) {
        print_ntp_usage();
        return 1;
    }

    if (s_ntp_args.sub->count == 0) {
        cmd_ntp_status();
        return 0;
    }

    const char *sub = s_ntp_args.sub->sval[0];
    if (strcasecmp(sub, "status") == 0 && s_ntp_args.arg->count == 0) {
        cmd_ntp_status();
        return 0;
    }

    if (strcasecmp(sub, "server") == 0 || strcasecmp(sub, "set") == 0) {
        if (s_ntp_args.arg->count == 0) {
            bridge_config_t cfg;
            console_get_effective_cfg(&cfg);
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "NTP Server: %s\r\n",
                     cfg.ntp_server[0] ? cfg.ntp_server : "pool.ntp.org (default)");
            write_str(s_out_buf);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            return 0;
        }
        const char *host = (strcasecmp(s_ntp_args.arg->sval[0], "default") == 0)
            ? ""
            : s_ntp_args.arg->sval[0];
        if (!stage_config_mutation(mut_ntp_server, (void *)host, false,
                                   "invalid_ntp_server",
                                   "Invalid NTP server (must be hostname/IPv4, max 64 chars).")) {
            return 1;
        }
        bridge_config_t cfg;
        console_get_effective_cfg(&cfg);
        clock_trust_reconfigure_sntp(cfg.ntp_enabled, cfg.ntp_server);
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "NTP server set to %s (staged).\r\n",
                 cfg.ntp_server[0] ? cfg.ntp_server : "pool.ntp.org");
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        write_str(s_out_buf);
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "clear") == 0 && s_ntp_args.arg->count == 0) {
        if (!stage_config_mutation(mut_ntp_server, (void *)"", false,
                                   "invalid_ntp_server", "Failed to clear NTP server.")) {
            return 1;
        }
        bridge_config_t cfg;
        console_get_effective_cfg(&cfg);
        clock_trust_reconfigure_sntp(cfg.ntp_enabled, cfg.ntp_server);
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        write_str("NTP server set to pool.ntp.org (staged).\r\n");
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "enable") == 0 && s_ntp_args.arg->count == 0) {
        if (!stage_config_mutation(mut_ntp_enable, NULL, false,
                                   "config_save_failed", "Failed to stage NTP enable.")) {
            return 1;
        }
        bridge_config_t cfg;
        console_get_effective_cfg(&cfg);
        clock_trust_reconfigure_sntp(true, cfg.ntp_server);
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        write_str("NTP enabled (staged).\r\n");
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "disable") == 0 && s_ntp_args.arg->count == 0) {
        if (!stage_config_mutation(mut_ntp_disable, NULL, false,
                                   "config_save_failed", "Failed to stage NTP disable.")) {
            return 1;
        }
        bridge_config_t cfg;
        console_get_effective_cfg(&cfg);
        clock_trust_reconfigure_sntp(false, cfg.ntp_server);
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        write_str("NTP disabled (staged).\r\n");
        console_print_save_reminder();
        return 0;
    }

    if (strcasecmp(sub, "sync") == 0 && s_ntp_args.arg->count == 0) {
        write_str("Syncing NTP (up to 5 s)...\r\n");
        esp_err_t err = clock_trust_sync_now(5000U);
        if (err == ESP_ERR_INVALID_STATE) {
            write_str("error: ntp_disabled: NTP is disabled (run 'ntp enable').\r\n");
            return 1;
        }
        if (err == ESP_OK) {
            char utc_buf[36];
            format_utc_time((int64_t)time(NULL), utc_buf, sizeof(utc_buf));
            snprintf(s_out_buf, sizeof(s_out_buf), "Synced: %s\r\n", utc_buf);
            write_str(s_out_buf);
        } else {
            write_str("NTP sync timed out (network may be offline or server unreachable).\r\n");
        }
        return 0;
    }

    if (strcasecmp(sub, "tz") == 0) {
        if (s_ntp_args.arg->count == 0) {
            bridge_config_t cfg;
            console_get_effective_cfg(&cfg);
            int64_t now = (int64_t)time(NULL);
            char local_buf[48];
            char utc_buf[36];
            format_local_time(now, local_buf, sizeof(local_buf));
            format_utc_time(now, utc_buf, sizeof(utc_buf));
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "Timezone:   %s\r\nLocal Time: %s\r\nUTC Time:   %s\r\n",
                     cfg.timezone[0] ? cfg.timezone : "UTC0",
                     local_buf,
                     utc_buf);
            write_str(s_out_buf);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            return 0;
        }
        char posix_tz[65];
        if (!clock_trust_resolve_tz(s_ntp_args.arg->sval[0], posix_tz, sizeof(posix_tz))) {
            write_str("error: invalid_tz: Unknown timezone or invalid POSIX TZ string.\r\n");
            return 1;
        }
        if (!stage_config_mutation(mut_ntp_tz, posix_tz, false,
                                   "invalid_tz", "Failed to stage timezone.")) {
            return 1;
        }
        clock_trust_apply_tz(posix_tz);
        char local_buf[48];
        format_local_time((int64_t)time(NULL), local_buf, sizeof(local_buf));
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Timezone set to %s (local: %s, staged).\r\n",
                 posix_tz, local_buf);
        write_str(s_out_buf);
        console_print_save_reminder();
        return 0;
    }

    static const char *const k_ntp_subs[] = {
        "status", "server", "set", "clear", "enable", "disable", "sync", "tz",
    };
    print_unknown_subcmd("ntp", sub, k_ntp_subs, sizeof(k_ntp_subs) / sizeof(k_ntp_subs[0]));
    return 1;
}

/* ---------------- wifi & ble (CONFIG_DKS_ENABLE_WIRELESS only) ---------------- */


#ifdef CONFIG_DKS_ENABLE_WIRELESS
static esp_err_t mut_wifi_off(bridge_config_t *cfg, void *ctx)
{
    (void)ctx;
    cfg->wifi_ssid[0] = '\0';
    cfg->wifi_pass[0] = '\0';
    return ESP_OK;
}

typedef struct {
    const char *ssid;
    const char *pass;
} wifi_save_ctx_t;

static esp_err_t mut_wifi_save(bridge_config_t *cfg, void *ctx)
{
    const wifi_save_ctx_t *w = (const wifi_save_ctx_t *)ctx;
    if (strlen(w->ssid) >= sizeof(cfg->wifi_ssid) || strlen(w->pass) >= sizeof(cfg->wifi_pass)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(cfg->wifi_ssid, w->ssid, sizeof(cfg->wifi_ssid));
    strlcpy(cfg->wifi_pass, w->pass, sizeof(cfg->wifi_pass));
    cfg->configured = true;
    return ESP_OK;
}

static void cmd_wifi_show(void)
{
    bridge_config_t cfg;
    wifi_status_t wifi;
    console_get_effective_cfg(&cfg);
    wifi_mgr_get_status(&wifi);

    snprintf(s_out_buf, sizeof(s_out_buf),
             "Wi-Fi Mode:       %d\r\n"
             "Connected:        %s\r\n"
             "Configured SSID:  %s\r\n"
             "Active IP:        %s\r\n"
             "RSSI:             %d dBm\r\n",
             (int)wifi.mode,
             wifi.connected ? "yes" : "no",
             cfg.wifi_ssid[0] ? cfg.wifi_ssid : "(none)",
             wifi.ip_str[0] ? wifi.ip_str : "-",
             (int)wifi.rssi);
    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

static bool is_valid_wifi_pass(const char *pass)
{
    if (!pass) {
        return false;
    }
    size_t len = strlen(pass);
    if (len == 0U) {
        return true;
    }
    if (len >= 8U && len <= 63U) {
        return true;
    }
    if (len == 64U) {
        for (size_t i = 0; i < 64U; i++) {
            if (!isxdigit((unsigned char)pass[i])) {
                return false;
            }
        }
        return true;
    }
    return false;
}

static void cmd_setup_wifi(void)
{
    (void)log_ring_set_dialog_active(true);

    static char chosen_ssid[33];
    static char chosen_pass[65];
    chosen_ssid[0] = '\0';
    chosen_pass[0] = '\0';

    {
        wifi_status_t cur_wifi;
        wifi_mgr_get_status(&cur_wifi);
        eth_status_t cur_eth;
        eth_mgr_get_status(&cur_eth);
        if (cur_wifi.connected && !cur_eth.has_ip && ws_bridge_is_session_active()) {
            write_str("A board session is open over Wi-Fi; scanning/joining will drop it.\r\n"
                      "Continue? [y/N]: ");
            if (!read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, true, false) ||
                (s_prompt_buf[0] != 'y' && s_prompt_buf[0] != 'Y')) {
                write_str("Cancelled.\r\n");
                goto done;
            }
        }
    }

    write_str("Scanning Wi-Fi networks (2.4/5 GHz)...\r\n");
    static wifi_ap_record_t records[20];
    uint16_t found = 0;
    esp_err_t err = wifi_mgr_scan(records, 20, &found);
    if (err != ESP_OK) {
        snprintf(s_out_buf, sizeof(s_out_buf), "Scan failed: %s\r\n", esp_err_to_name(err));
        write_str(s_out_buf);
    } else if (found == 0) {
        write_str("No networks found.\r\n");
    } else {
        for (uint16_t i = 0; i < found; i++) {
            char list_ssid[33];
            (void)dks_display_sanitize((const char *)records[i].ssid, list_ssid, sizeof(list_ssid));
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "  %2u) %-32s  %4d dBm  ch=%u\r\n",
                     (unsigned)(i + 1U),
                     list_ssid,
                     (int)records[i].rssi,
                     (unsigned)records[i].primary);
            write_str(s_out_buf);
        }
    }

    write_str("Enter SSID (or number from list, blank to cancel): ");
    if (!read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, true, false) ||
        s_prompt_buf[0] == '\0') {
        write_str("Cancelled.\r\n");
        goto done;
    }

    bool is_num = true;
    unsigned idx = 0;
    for (size_t i = 0; s_prompt_buf[i] != '\0'; i++) {
        if (s_prompt_buf[i] < '0' || s_prompt_buf[i] > '9') {
            is_num = false;
            break;
        }
        idx = idx * 10U + (unsigned)(s_prompt_buf[i] - '0');
    }
    if (is_num && idx >= 1U && idx <= found) {
        strlcpy(chosen_ssid, (const char *)records[idx - 1U].ssid, sizeof(chosen_ssid));
    } else {
        if (strlen(s_prompt_buf) >= sizeof(chosen_ssid)) {
            write_str("error: invalid_wifi: SSID must be 1-32 bytes.\r\n");
            goto done;
        }
        strlcpy(chosen_ssid, s_prompt_buf, sizeof(chosen_ssid));
    }

    write_str("Enter Wi-Fi password (blank for open): ");
    if (!read_prompt_line(chosen_pass, sizeof(chosen_pass), CONSOLE_PROMPT_MS, false, true)) {
        write_str("Cancelled.\r\n");
        goto done;
    }
    if (!is_valid_wifi_pass(chosen_pass)) {
        write_str("error: invalid_wifi: Password must be empty, 8-63 characters, or 64 hex characters.\r\n");
        goto done;
    }

    char safe_ssid[33];
    (void)dks_display_sanitize(chosen_ssid, safe_ssid, sizeof(safe_ssid));
    snprintf(s_out_buf, sizeof(s_out_buf), "Testing connection to '%s' (up to 20s)...\r\n", safe_ssid);
    write_str(s_out_buf);

    const char *reason = NULL;
    err = wifi_mgr_try_join(chosen_ssid, chosen_pass, 20000, &reason);
    bool join_ok = (err == ESP_OK);
    if (!join_ok) {
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Could not join: %s. Save anyway? [y/N]: ",
                 reason ? reason : "error");
        write_str(s_out_buf);
    } else {
        wifi_status_t wifi;
        wifi_mgr_get_status(&wifi);
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "Connected! IP=%s\r\nSave credentials to NVS? [y/N]: ",
                 wifi.ip_str[0] ? wifi.ip_str : "-");
        write_str(s_out_buf);
    }

    if (read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, true, false) &&
        (s_prompt_buf[0] == 'y' || s_prompt_buf[0] == 'Y')) {
        wifi_save_ctx_t wctx = { .ssid = chosen_ssid, .pass = chosen_pass };
        if (stage_config_mutation(mut_wifi_save, &wctx, true,
                                  "config_save_failed", "Failed to stage Wi-Fi credentials.")) {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "Staged WiFi \"%s\" (restart required on save).\r\n",
                     safe_ssid);
            write_str(s_out_buf);
            console_print_save_reminder();
        } else if (join_ok) {
            bridge_config_t prev_cfg;
            config_store_get(&prev_cfg);
            wifi_mgr_restore_from_config(&prev_cfg);
            mbedtls_platform_zeroize(&prev_cfg, sizeof(prev_cfg));
        }
    } else {
        if (join_ok) {
            bridge_config_t prev_cfg;
            config_store_get(&prev_cfg);
            wifi_mgr_restore_from_config(&prev_cfg);
            mbedtls_platform_zeroize(&prev_cfg, sizeof(prev_cfg));
        }
        write_str("Not saved.\r\n");
    }

done:
    mbedtls_platform_zeroize(chosen_pass, sizeof(chosen_pass));
    mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
    {
        uint32_t held = log_ring_set_dialog_active(false);
        if (held > 0U) {
            snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
            write_str(s_out_buf);
        }
    }
}

static void cmd_wifi_eap_status(void)
{
    wifi_eap_summary_t s;
    bool staged_eap_clear = false;
    wifi_eap_config_t staged_eap_cfg;
    if (console_stage_eap_get(&staged_eap_clear, &staged_eap_cfg)) {
        memset(&s, 0, sizeof(s));
        if (!staged_eap_clear) {
            s.enabled = staged_eap_cfg.enabled;
            s.method = staged_eap_cfg.method;
            strlcpy(s.identity, staged_eap_cfg.identity, sizeof(s.identity));
            strlcpy(s.username, staged_eap_cfg.username, sizeof(s.username));
            s.pass_set = (staged_eap_cfg.password[0] != '\0');
            mbedtls_platform_zeroize(&staged_eap_cfg, sizeof(staged_eap_cfg));
        }
    } else {
        wifi_eap_get_summary(&s);
    }
    snprintf(s_out_buf, sizeof(s_out_buf),
             "EAP:       %s\r\n"
             "Method:    %s\r\n"
             "Username:  %s\r\n"
             "Identity:  %s\r\n"
             "Password:  %s\r\n",
             s.enabled ? "enabled" : "disabled",
             (s.method == WIFI_EAP_METHOD_PEAP) ? "peap" : (s.method == WIFI_EAP_METHOD_TTLS) ? "ttls" : "-",
             s.username[0] ? s.username : "-",
             s.identity[0] ? s.identity : "(anonymous)",
             s.pass_set ? "set" : "not set");
    write_str(s_out_buf);
}

static int cmd_wifi_eap_set(const char *method_s, const char *ssid, const char *user, const char *identity)
{
    wifi_eap_method_t method = WIFI_EAP_METHOD_NONE;
    if (method_s != NULL && strcasecmp(method_s, "peap") == 0) {
        method = WIFI_EAP_METHOD_PEAP;
    } else if (method_s != NULL && strcasecmp(method_s, "ttls") == 0) {
        method = WIFI_EAP_METHOD_TTLS;
    }
    if (method == WIFI_EAP_METHOD_NONE || ssid == NULL || user == NULL ||
        ssid[0] == '\0' || user[0] == '\0') {
        print_wifi_usage();
        return 1;
    }
    if (strlen(ssid) > 32U || strlen(user) > WIFI_EAP_USERNAME_MAX ||
        (identity != NULL && strlen(identity) > WIFI_EAP_IDENTITY_MAX)) {
        write_str("error: invalid_args: SSID max 32, user/identity max 64 bytes\r\n");
        return 1;
    }

    static wifi_eap_config_t eap;
    int ret = 1;
    memset(&eap, 0, sizeof(eap));
    (void)log_ring_set_dialog_active(true);

    write_str("Enter 802.1X password (hidden): ");
    /* echo off + mask off: nothing is printed; read_prompt_line bypasses linenoise history */
    if (!read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, false, false) ||
        s_prompt_buf[0] == '\0') {
        write_str("Cancelled.\r\n");
        goto done;
    }
    if (strlen(s_prompt_buf) > WIFI_EAP_PASS_MAX) {
        write_str("error: invalid_args: password max 128 bytes\r\n");
        goto done;
    }

    eap.enabled = true;
    eap.method = method;
    strlcpy(eap.username, user, sizeof(eap.username));
    if (identity != NULL) {
        strlcpy(eap.identity, identity, sizeof(eap.identity));
    }
    strlcpy(eap.password, s_prompt_buf, sizeof(eap.password));
    mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));

    wifi_save_ctx_t wctx = { .ssid = ssid, .pass = "" };
    if (!stage_config_mutation(mut_wifi_save, &wctx, true,
                               "config_save_failed", "Failed to stage Wi-Fi SSID.")) {
        goto done;
    }
    console_stage_eap_set(&eap);
    console_stage_mark_needs_restart();
    write_str("Staged 802.1X Wi-Fi (restart required on save).\r\n");
    console_print_save_reminder();
    ret = 0;

done:
    mbedtls_platform_zeroize(&eap, sizeof(eap));
    mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
    {
        uint32_t held = log_ring_set_dialog_active(false);
        if (held > 0U) {
            snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
            write_str(s_out_buf);
        }
    }
    return ret;
}

static int cmd_wifi_eap_clear(void)
{
    console_stage_eap_clear();
    console_stage_mark_needs_restart();
    write_str("Staged 802.1X credentials: clear (restart required on save).\r\n");
    console_print_save_reminder();
    return 0;
}

static struct {
    struct arg_str *sub;
    struct arg_str *a1;
    struct arg_str *a2;
    struct arg_str *a3;
    struct arg_str *a4;
    struct arg_str *a5;
    struct arg_end *end;
} s_wifi_args;

static int cmd_wifi_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_wifi_usage();
        return 0;
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_wifi_args);
    if (nerrors != 0) {
        print_wifi_usage();
        return 1;
    }
    if (s_wifi_args.sub->count == 0) {
        cmd_wifi_show();
        cmd_wifi_eap_status();
        return 0;
    }
    const char *sub = s_wifi_args.sub->sval[0];
    if (strcasecmp(sub, "eap") == 0) {
        const char *e1 = (s_wifi_args.a1->count > 0) ? s_wifi_args.a1->sval[0] : NULL;
        if (e1 == NULL || (strcasecmp(e1, "status") == 0 && s_wifi_args.a2->count == 0)) {
            cmd_wifi_eap_status();
            return 0;
        }
        if (strcasecmp(e1, "clear") == 0 && s_wifi_args.a2->count == 0) {
            return cmd_wifi_eap_clear();
        }
        if (strcasecmp(e1, "set") == 0) {
            return cmd_wifi_eap_set(
                (s_wifi_args.a2->count > 0) ? s_wifi_args.a2->sval[0] : NULL,
                (s_wifi_args.a3->count > 0) ? s_wifi_args.a3->sval[0] : NULL,
                (s_wifi_args.a4->count > 0) ? s_wifi_args.a4->sval[0] : NULL,
                (s_wifi_args.a5->count > 0) ? s_wifi_args.a5->sval[0] : NULL);
        }
        print_wifi_usage();
        return 1;
    }
    if (strcasecmp(sub, "setup") == 0) {
        cmd_setup_wifi();
        return 0;
    }
    if (strcasecmp(sub, "off") == 0) {
        if (!stage_config_mutation(mut_wifi_off, NULL, true, "config_save_failed",
                                   "Failed to stage Wi-Fi off.")) {
            return 1;
        }
        write_str("Staged Wi-Fi: off (restart required on save).\r\n");
        console_print_save_reminder();
        return 0;
    }
    static const char *const k_wifi_subs[] = { "setup", "off", "eap" };
    print_unknown_subcmd("wifi", sub, k_wifi_subs, sizeof(k_wifi_subs) / sizeof(k_wifi_subs[0]));
    return 1;
}

#endif

static struct {
    struct arg_str *sub;
    struct arg_str *date;
    struct arg_str *time;
    struct arg_end *end;
} s_rtc_args;

static void cmd_rtc_status(void)
{
    bridge_config_t cfg;
    clock_trust_ntp_status_t st;
    console_get_effective_cfg(&cfg);
    clock_trust_get_ntp_status(&st);
    char utc_buf[36];
    char local_buf[48];
    char floor_buf[36];
    format_utc_time(st.now_epoch, utc_buf, sizeof(utc_buf));
    format_local_time(st.now_epoch, local_buf, sizeof(local_buf));
    format_utc_time(st.floor_epoch, floor_buf, sizeof(floor_buf));
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Local:   %s\r\n"
             "UTC:     %s\r\n"
             "Epoch:   %" PRId64 "\r\n"
             "Source:  %s\r\n"
             "Floor:   %" PRId64 " (%s)\r\n"
             "TZ:      %s\r\n",
             local_buf, utc_buf, st.now_epoch, clock_trust_get_source(),
             st.floor_epoch, floor_buf, cfg.timezone[0] ? cfg.timezone : "UTC0");
    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

static int cmd_rtc_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_rtc_usage();
        return 0;
    }
    if (arg_parse(argc, argv, (void **)&s_rtc_args) != 0) {
        print_rtc_usage();
        return 1;
    }
    if (s_rtc_args.sub->count == 0 || (strcasecmp(s_rtc_args.sub->sval[0], "status") == 0 &&
                                      s_rtc_args.date->count == 0)) {
        cmd_rtc_status();
        return 0;
    }
    const char *sub = s_rtc_args.sub->sval[0];
    if (strcasecmp(sub, "sync") == 0 && s_rtc_args.date->count == 0) {
        write_str("Syncing NTP (up to 5 s)...\r\n");
        esp_err_t err = clock_trust_sync_now(5000U);
        if (err == ESP_ERR_INVALID_STATE) {
            write_str("error: ntp_disabled: NTP is disabled (run 'ntp enable').\r\n");
            return 1;
        }
        if (err != ESP_OK) {
            write_str("NTP sync timed out (network may be offline or server unreachable).\r\n");
            return 1;
        }
        cmd_rtc_status();
        return 0;
    }
    if (strcasecmp(sub, "set") == 0) {
        int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
        char tail = 0;
        if (s_rtc_args.date->count == 0 || s_rtc_args.time->count == 0 ||
            sscanf(s_rtc_args.date->sval[0], "%d-%d-%d%c", &y, &mo, &d, &tail) != 3 ||
            sscanf(s_rtc_args.time->sval[0], "%d:%d:%d%c", &h, &mi, &s, &tail) != 3 ||
            y < 1970 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31 ||
            h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 59) {
            print_rtc_usage();
            return 1;
        }
        int64_t epoch = dks_clock_utc_to_epoch(y, mo, d, h, mi, s);
        esp_err_t err = clock_trust_set_manual_utc(epoch);
        if (err == ESP_ERR_INVALID_ARG) {
            clock_trust_ntp_status_t st;
            clock_trust_get_ntp_status(&st);
            char floor_buf[36];
            format_utc_time(st.floor_epoch, floor_buf, sizeof(floor_buf));
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "error: below_floor: time is earlier than the clock floor (%s).\r\n", floor_buf);
            write_str(s_out_buf);
            return 1;
        }
        if (err != ESP_OK) {
            write_str("error: set_failed: settimeofday failed.\r\n");
            return 1;
        }
        write_str("Clock set (UTC). If NTP is enabled it will be corrected on the next sync.\r\n");
        cmd_rtc_status();
        return 0;
    }
    static const char *const k_rtc_subs[] = { "status", "set", "sync" };
    print_unknown_subcmd("rtc", sub, k_rtc_subs, sizeof(k_rtc_subs) / sizeof(k_rtc_subs[0]));
    return 1;
}

static const dks_cmd_desc_t k_net_cmds[] = {
    { "net",    "Network", "Ethernet, DNS, mDNS, syslog, watchdog, and tests", print_net_usage,    cmd_net_fn,    &s_net_args,    false },
    { "ntp",    "Network", "SNTP time sync and timezone",                      print_ntp_usage,    cmd_ntp_fn,    &s_ntp_args,    false },
    { "rtc",    "Network", "Hardware clock and manual time",                   print_rtc_usage,    cmd_rtc_fn,    &s_rtc_args,    false },
    { "server", "Network", "Cloud WebSocket server host",                      print_server_usage, cmd_server_fn, &s_server_args, false },
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    { "wifi",   "Network", "Wi-Fi setup and 802.1X EAP",                       print_wifi_usage,   cmd_wifi_fn,   &s_wifi_args,   true  },
#endif
};

void console_net_register_commands(void)
{
    s_net_args.sub = arg_str0(NULL, NULL, "<dhcp|static|hostname|mdns|dns|info|ping|lookup|test|eth|syslog|watchdog>", "Subcommand");
    s_net_args.a1 = arg_str0(NULL, NULL, "[arg1]", "Argument 1");
    s_net_args.a2 = arg_str0(NULL, NULL, "[arg2]", "Argument 2");
    s_net_args.a3 = arg_str0(NULL, NULL, "[arg3]", "Argument 3");
    s_net_args.a4 = arg_str0(NULL, NULL, "[arg4]", "Argument 4");
    s_net_args.end = arg_end(2);

    s_rtc_args.sub = arg_str0(NULL, NULL, "<status|set|sync>", "Subcommand");
    s_rtc_args.date = arg_str0(NULL, NULL, "[YYYY-MM-DD]", "UTC date (set)");
    s_rtc_args.time = arg_str0(NULL, NULL, "[HH:MM:SS]", "UTC time (set)");
    s_rtc_args.end = arg_end(2);

    s_server_args.sub = arg_str0(NULL, NULL, "<set|clear>", "Subcommand");
    s_server_args.host = arg_str0(NULL, NULL, "[host[:443]]", "Server host");
    s_server_args.end = arg_end(2);

    s_ntp_args.sub = arg_str0(NULL, NULL, "<status|server|set|clear|enable|disable|sync|tz>", "Subcommand");
    s_ntp_args.arg = arg_str0(NULL, NULL, "[host|tz]", "NTP server host or timezone");
    s_ntp_args.end = arg_end(2);

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    s_wifi_args.sub = arg_str0(NULL, NULL, "<setup|off|eap>", "Subcommand");
    s_wifi_args.a1 = arg_str0(NULL, NULL, "[arg1]", "Argument 1");
    s_wifi_args.a2 = arg_str0(NULL, NULL, "[arg2]", "Argument 2");
    s_wifi_args.a3 = arg_str0(NULL, NULL, "[arg3]", "Argument 3");
    s_wifi_args.a4 = arg_str0(NULL, NULL, "[arg4]", "Argument 4");
    s_wifi_args.a5 = arg_str0(NULL, NULL, "[arg5]", "Argument 5");
    s_wifi_args.end = arg_end(2);
#endif

    for (size_t i = 0; i < sizeof(k_net_cmds) / sizeof(k_net_cmds[0]); i++) {
        console_register_cmd(&k_net_cmds[i]);
    }
}

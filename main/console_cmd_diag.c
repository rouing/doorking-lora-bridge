#include "console_internal.h"

static void print_ota_usage(void)
{
    write_str(
        "ota - Check firmware status or install OTA updates\r\n\r\n"
        "USAGE\r\n"
        "  ota\r\n"
        "  ota status\r\n"
        "  ota watch\r\n"
        "  ota update <latest|version>\r\n\r\n"
        "EXAMPLES\r\n"
        "  ota\r\n"
        "  ota update latest\r\n"
        "  ota update 1.15.2\r\n");
}


#ifdef CONFIG_DKS_ENABLE_WIRELESS
static void print_ble_usage(void)
{
    write_str(
        "ble - Control offline BLE provisioning\r\n\r\n"
        "USAGE\r\n"
        "  ble\r\n"
        "  ble status\r\n"
        "  ble start\r\n"
        "  ble stop\r\n\r\n"
        "EXAMPLES\r\n"
        "  ble\r\n"
        "  ble start\r\n"
        "  ble stop\r\n");
}
#endif

static void print_status_usage(void)
{
    write_str(
        "status - Show system, network, serial, and radio summary\r\n\r\n"
        "USAGE\r\n"
        "  status\r\n\r\n"
        "EXAMPLES\r\n"
        "  status\r\n"
        "  net info\r\n");
}

static void print_uptime_usage(void)
{
    write_str(
        "uptime - Show uptime, local/UTC time, reset reason, and free memory\r\n\r\n"
        "USAGE\r\n"
        "  uptime\r\n\r\n"
        "EXAMPLES\r\n"
        "  uptime\r\n"
        "  rtc\r\n");
}

static void print_id_usage(void)
{
    write_str(
        "id - Show bridge ID, variant, key source, and claim code\r\n\r\n"
        "USAGE\r\n"
        "  id\r\n\r\n"
        "EXAMPLES\r\n"
        "  id\r\n"
        "  claim-code\r\n");
}

static void print_diag_usage(void)
{
    write_str(
        "diag - Show heap, task stacks, security, and crash diagnostics\r\n\r\n"
        "USAGE\r\n"
        "  diag\r\n\r\n"
        "EXAMPLES\r\n"
        "  diag\r\n"
        "  tasks\r\n"
        "  heap\r\n");
}

static void print_tasks_usage(void)
{
    write_str(
        "tasks - Show FreeRTOS task states, priorities, and stack high-water marks\r\n\r\n"
        "USAGE\r\n"
        "  tasks\r\n\r\n"
        "EXAMPLES\r\n"
        "  tasks\r\n"
        "  diag\r\n");
}

static void print_heap_usage(void)
{
    write_str(
        "heap - Show capability-specific heap free, min-free, largest block, and fragmentation\r\n\r\n"
        "USAGE\r\n"
        "  heap\r\n\r\n"
        "EXAMPLES\r\n"
        "  heap\r\n"
        "  diag\r\n");
}

static void print_nvs_usage(void)
{
    write_str(
        "nvs - Inspect NVS keys and non-secret values (secrets always redacted)\r\n\r\n"
        "USAGE\r\n"
        "  nvs dump [namespace]\r\n"
        "  nvs get <namespace> <key>\r\n\r\n"
        "EXAMPLES\r\n"
        "  nvs dump\r\n"
        "  nvs dump bridge_cfg\r\n"
        "  nvs get bridge_cfg server_host\r\n");
}

static void print_loglevel_usage(void)
{
    write_str(
        "loglevel - Set runtime ESP_LOG verbosity for a tag or all tags (*)\r\n\r\n"
        "USAGE\r\n"
        "  loglevel <tag> <none|error|warn|info|debug|verbose>\r\n"
        "  loglevel <none|error|warn|info|debug|verbose>\r\n\r\n"
        "EXAMPLES\r\n"
        "  loglevel eh_host_feat_rpc error\r\n"
        "  loglevel ws_link debug\r\n"
        "  loglevel * warn\r\n");
}

static void print_claim_code_usage(void)
{
    write_str(
        "claim-code - Show RAM claim code for linking this bridge\r\n\r\n"
        "USAGE\r\n"
        "  claim-code\r\n\r\n"
        "EXAMPLES\r\n"
        "  claim-code\r\n"
        "  login\r\n");
}

static void print_logs_usage(void)
{
    write_str(
        "logs - Print buffered console and system log lines\r\n\r\n"
        "USAGE\r\n"
        "  logs\r\n\r\n"
        "EXAMPLES\r\n"
        "  logs\r\n"
        "  log on\r\n");
}

static void print_log_usage(void)
{
    write_str(
        "log - Enable or disable live log output on UART0\r\n\r\n"
        "USAGE\r\n"
        "  log <on|off>\r\n\r\n"
        "EXAMPLES\r\n"
        "  log on\r\n"
        "  log off\r\n");
}


static void print_restart_usage(void)
{
    write_str(
        "restart - Reboot the bridge (gated by active session/radio)\r\n\r\n"
        "USAGE\r\n"
        "  restart\r\n\r\n"
        "EXAMPLES\r\n"
        "  restart\r\n"
        "  status\r\n");
}


static void print_reset_settings_usage(void)
{
    write_str(
        "reset-settings - Wipe NVS settings while keeping device identity\r\n\r\n"
        "USAGE\r\n"
        "  reset-settings [-y|--yes]\r\n\r\n"
        "EXAMPLES\r\n"
        "  reset-settings\r\n"
        "  reset-settings -y\r\n");
}

static void print_factory_reset_usage(void)
{
    write_str(
        "factory-reset - Wipe all NVS data (preserves hardware eFuse key)\r\n\r\n"
        "USAGE\r\n"
        "  factory-reset [-y|--yes]\r\n\r\n"
        "EXAMPLES\r\n"
        "  factory-reset\r\n"
        "  factory-reset -y\r\n");
}


static struct {
    struct arg_end *end;
} s_id_args;

static int cmd_id_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("id");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_id_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_id_args.end, argv[0]);
        return 1;
    }

    bridge_config_t cfg;
    config_store_get(&cfg);

    const char *id = device_identity_get_id();
    char fmt_id[24];
    if (strlen(id) == DEVICE_ID_HEX_LEN) {
        snprintf(fmt_id, sizeof(fmt_id), "%.4s-%.4s-%.4s-%.4s", id, id + 4, id + 8, id + 12);
    } else {
        snprintf(fmt_id, sizeof(fmt_id), "%s", id);
    }

    char claim_line[48] = "Linked: yes";
    if (!cfg.linked) {
        char code[10];
        if (ws_bridge_get_claim_code(code)) {
            snprintf(claim_line, sizeof(claim_line), "Claim Code: %s", code);
        } else {
            snprintf(claim_line, sizeof(claim_line), "Claim Code: (unavailable)");
        }
    }

    snprintf(s_out_buf, sizeof(s_out_buf),
             "Bridge ID: %s (%s)\r\n"
             "Variant:   %s\r\n"
             "Key Src:   %s\r\n"
             "%s\r\n",
             fmt_id, id,
             CONFIG_DKS_BOARD_VARIANT,
             device_identity_get_key_source(),
             claim_line);
    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return 0;
}

static struct {
    struct arg_end *end;
} s_claim_args;

static int cmd_claim_code_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("claim-code");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_claim_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_claim_args.end, argv[0]);
        return 1;
    }

    bridge_config_t cfg;
    config_store_get(&cfg);

    if (cfg.linked) {
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        write_str("Device is already linked.\r\n");
        return 0;
    }

    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    char code[10];
    if (!ws_bridge_get_claim_code(code)) {
        write_str("Claim Code: (unavailable)\r\n");
        return 0;
    }

    snprintf(s_out_buf, sizeof(s_out_buf), "Claim Code: %s\r\n", code);
    write_str(s_out_buf);
    return 0;
}

static struct {
    struct arg_end *end;
} s_status_args;

static int cmd_status_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("status");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_status_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_status_args.end, argv[0]);
        return 1;
    }

    bridge_config_t cfg;
    eth_status_t eth;
    ws_bridge_status_t ws;
    usb_host_status_t usb;
    diag_heap_info_t heap;
    diag_crash_summary_t crash;

    console_get_effective_cfg(&cfg);
    eth_mgr_get_status(&eth);
    ws_bridge_get_status(&ws);
    usb_serial_host_get_status(&usb);
    diag_heap(&heap);
    bool has_crash = diag_get_crash_summary(&crash, true);

    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    unsigned chip_major = (unsigned)(chip_info.revision / 100U);
    unsigned chip_minor = (unsigned)(chip_info.revision % 100U);
    uint64_t uptime_s = (uint64_t)(esp_timer_get_time() / 1000000ULL);

    const char *prof_ver = dks_at_profile_validate(dks_at_profile_default()) ? "verified" : "unverified";

    int pos = snprintf(
        s_out_buf, sizeof(s_out_buf),
        "Firmware:   %s (%s, chipRev=%u.%u)\r\n"
        "Key Source: %s (init=%s)\r\n"
        "Linked:     %s\r\n"
        "Uptime:     %" PRIu64 " s\r\n"
        "Reset:      %s\r\n"
        "Clock:      %s\r\n"
        "Ethernet:   %s (IP=%s, MAC=%s)\r\n",
        esp_app_get_description()->version,
        CONFIG_DKS_BOARD_VARIANT,
        chip_major, chip_minor,
        device_identity_get_key_source(),
        device_identity_get_init_reason_str(),
        cfg.linked ? "yes" : "no",
        uptime_s,
        diag_reset_reason(),
        clock_trust_is_sntp_synced() ? "sntp" : "floor",
        eth.link_up ? "up" : "down",
        eth.has_ip ? eth.ip_str : "-",
        eth.mac_str[0] ? eth.mac_str : "-");

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    wifi_status_t wifi;
    wifi_mgr_get_status(&wifi);
    if (pos > 0 && (size_t)pos < sizeof(s_out_buf)) {
        size_t rem = sizeof(s_out_buf) - (size_t)pos;
        int n = snprintf(s_out_buf + pos, rem,
                         "Wi-Fi:      %s (SSID=%s, IP=%s, RSSI=%d)\r\n",
                         wifi.connected ? "connected" : "disconnected",
                         wifi.sta_ssid[0] ? wifi.sta_ssid : "-",
                         wifi.ip_str[0] ? wifi.ip_str : "-",
                         (int)wifi.rssi);
        pos = (n < 0 || (size_t)n >= rem) ? (int)(sizeof(s_out_buf) - 1U) : (pos + n);
    }
#endif

    if (pos > 0 && (size_t)pos < sizeof(s_out_buf)) {
        size_t rem = sizeof(s_out_buf) - (size_t)pos;
        int n = snprintf(
            s_out_buf + pos, rem,
            "Server:     %s (stage=%s, state=%s)\r\n"
            "Serial:     %s (%" PRIu32 " 8N1, VID:PID=%04X:%04X)\r\n"
            "Radio:      %s (profile: %s, update_mode=%s)\r\n"
            "Heap:       internal free=%u B, min=%u B\r\n"
            "Log Drops:  %" PRIu32 "\r\n",
            cfg.server_host[0] ? cfg.server_host : "(not set)",
            ws_bridge_get_server_stage(),
            ws_bridge_get_server_state(),
            usb.connected ? "ready" : "disconnected",
            usb.baud_rate,
            (unsigned)usb.vid,
            (unsigned)usb.pid,
            radio_txn_get_state_str(),
            prof_ver,
            radio_txn_is_update_mode() ? "yes" : "no",
            (unsigned)heap.internal_free_bytes,
            (unsigned)heap.internal_min_free_bytes,
            log_ring_get_dropped_count());
        pos = (n < 0 || (size_t)n >= rem) ? (int)(sizeof(s_out_buf) - 1U) : (pos + n);
    }

    if (has_crash && crash.has_crash && pos > 0 && (size_t)pos < sizeof(s_out_buf)) {
        snprintf(s_out_buf + pos, sizeof(s_out_buf) - (size_t)pos,
                 "Last Crash: task=%s pc=0x%08" PRIX32 " cause=0x%08" PRIX32 " elf=%s\r\n",
                 crash.exc_task, crash.exc_pc, crash.ex_cause, crash.app_elf_sha256);
    }

    write_str(s_out_buf);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return 0;
}

static struct {
    struct arg_end *end;
} s_diag_args;

static int cmd_diag_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("diag");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_diag_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_diag_args.end, argv[0]);
        return 1;
    }

    diag_heap_info_t heap;
    diag_security_t sec;
    diag_crash_summary_t crash;
    diag_task_hwm_t hwms[16];

    diag_heap(&heap);
    diag_security_summary(&sec);
    bool has_crash = diag_get_crash_summary(&crash, false);
    size_t hwm_cnt = diag_stack_report(hwms, 16);

    int pos = snprintf(
        s_out_buf, sizeof(s_out_buf),
        "Reset:      %s\r\n"
        "Security:   key=%s, flash_enc=%s, nvs_enc=%s\r\n"
        "Heap Int:   free=%u B, min=%u B\r\n"
        "Heap PSRAM: free=%u B, min=%u B\r\n"
        "Log Drops:  %" PRIu32 "\r\n",
        diag_reset_reason(),
        sec.key_source ? sec.key_source : "unknown",
        sec.flash_encryption_enabled ? "yes" : "no",
        sec.nvs_encrypted ? "yes" : "no",
        (unsigned)heap.internal_free_bytes,
        (unsigned)heap.internal_min_free_bytes,
        (unsigned)heap.spiram_free_bytes,
        (unsigned)heap.spiram_min_free_bytes,
        log_ring_get_dropped_count());

    if (has_crash && crash.has_crash && pos > 0 && (size_t)pos < sizeof(s_out_buf)) {
        size_t rem = sizeof(s_out_buf) - (size_t)pos;
        int n = snprintf(s_out_buf + pos, rem,
                         "Core Dump:  task=%s pc=0x%08" PRIX32 " cause=0x%08" PRIX32 " elf=%s\r\n",
                         crash.exc_task, crash.exc_pc, crash.ex_cause, crash.app_elf_sha256);
        pos = (n < 0 || (size_t)n >= rem) ? (int)(sizeof(s_out_buf) - 1U) : (pos + n);
    }

    if (hwm_cnt > 0 && pos > 0 && (size_t)pos < sizeof(s_out_buf)) {
        size_t rem = sizeof(s_out_buf) - (size_t)pos;
        int n = snprintf(s_out_buf + pos, rem, "Task Stacks (min free B):\r\n");
        pos = (n < 0 || (size_t)n >= rem) ? (int)(sizeof(s_out_buf) - 1U) : (pos + n);
        for (size_t i = 0; i < hwm_cnt && (size_t)pos < sizeof(s_out_buf); i++) {
            rem = sizeof(s_out_buf) - (size_t)pos;
            n = snprintf(s_out_buf + pos, rem, "  %-16s %" PRIu32 "\r\n",
                         hwms[i].name, hwms[i].high_water_mark_bytes);
            pos = (n < 0 || (size_t)n >= rem) ? (int)(sizeof(s_out_buf) - 1U) : (pos + n);
        }
    }

    write_str(s_out_buf);
    return 0;
}

static struct {
    struct arg_end *end;
} s_logs_args;

static int cmd_logs_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("logs");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_logs_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_logs_args.end, argv[0]);
        return 1;
    }

    uint32_t next = 0;
    bool lost = false;
    size_t n = log_ring_read_since(0, s_out_buf, sizeof(s_out_buf) - 1U, &next, &lost);
    if (lost) {
        write_str("(older log lines overwritten)\r\n");
    }
    if (n == 0U) {
        write_str("(no buffered logs)\r\n");
        return 0;
    }
    s_out_buf[n] = '\0';
    write_str(s_out_buf);
    if (s_out_buf[n - 1U] != '\n') {
        write_str("\r\n");
    }
    return 0;
}

static struct {
    struct arg_str *mode;
    struct arg_end *end;
} s_log_args;

static int cmd_log_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("log");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_log_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_log_args.end, argv[0]);
        return 1;
    }
    const char *m = s_log_args.mode->sval[0];
    if (strcasecmp(m, "on") == 0) {
        log_ring_set_uart_enabled(true);
        write_str("UART log output enabled.\r\n");
        return 0;
    }
    if (strcasecmp(m, "off") == 0) {
        log_ring_set_uart_enabled(false);
        write_str("UART log output disabled.\r\n");
        return 0;
    }
    write_str("error: invalid_args: usage: log on|off\r\n");
    return 1;
}

static struct {
    struct arg_end *end;
} s_tasks_args;

#ifdef CONFIG_FREERTOS_USE_TRACE_FACILITY
static const char *task_state_str(eTaskState st)
{
    switch (st) {
    case eRunning:
        return "Run";
    case eReady:
        return "Rdy";
    case eBlocked:
        return "Blk";
    case eSuspended:
        return "Sus";
    case eDeleted:
        return "Del";
    default:
        return "?";
    }
}
#endif

static int cmd_tasks_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("tasks");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_tasks_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_tasks_args.end, argv[0]);
        return 1;
    }

#ifdef CONFIG_FREERTOS_USE_TRACE_FACILITY
    UBaseType_t n = uxTaskGetNumberOfTasks();
    size_t cap = (size_t)n + 4U;
    TaskStatus_t *arr = (TaskStatus_t *)heap_caps_malloc(
        cap * sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!arr) {
        arr = (TaskStatus_t *)malloc(cap * sizeof(TaskStatus_t));
    }
    if (!arr) {
        write_str("error: no_mem: unable to allocate task snapshot\r\n");
        return 1;
    }
    UBaseType_t got = uxTaskGetSystemState(arr, (UBaseType_t)cap, NULL);
    for (UBaseType_t i = 1; i < got; i++) {
        TaskStatus_t key = arr[i];
        UBaseType_t j = i;
        while (j > 0 && arr[j - 1].uxCurrentPriority < key.uxCurrentPriority) {
            arr[j] = arr[j - 1];
            j--;
        }
        arr[j] = key;
    }

#if (configTASKLIST_INCLUDE_COREID == 1)
    write_str("Name             State  Prio  Core  StackFree(B)\r\n");
    write_str("---------------  -----  ----  ----  ------------\r\n");
    for (UBaseType_t i = 0; i < got; i++) {
        char core_buf[8];
        if (arr[i].xCoreID == tskNO_AFFINITY) {
            snprintf(core_buf, sizeof(core_buf), "any");
        } else {
            snprintf(core_buf, sizeof(core_buf), "%d", (int)arr[i].xCoreID);
        }
        unsigned long stack_free_b = (unsigned long)arr[i].usStackHighWaterMark * sizeof(StackType_t);
        snprintf(s_out_buf, sizeof(s_out_buf), "%-15s  %-5s  %4u  %-4s  %lu\r\n",
                 arr[i].pcTaskName ? arr[i].pcTaskName : "?",
                 task_state_str(arr[i].eCurrentState),
                 (unsigned)arr[i].uxCurrentPriority,
                 core_buf,
                 stack_free_b);
        write_str(s_out_buf);
    }
#else
    write_str("Name             State  Prio  StackFree(B)\r\n");
    write_str("---------------  -----  ----  ------------\r\n");
    for (UBaseType_t i = 0; i < got; i++) {
        unsigned long stack_free_b = (unsigned long)arr[i].usStackHighWaterMark * sizeof(StackType_t);
        snprintf(s_out_buf, sizeof(s_out_buf), "%-15s  %-5s  %4u  %lu\r\n",
                 arr[i].pcTaskName ? arr[i].pcTaskName : "?",
                 task_state_str(arr[i].eCurrentState),
                 (unsigned)arr[i].uxCurrentPriority,
                 stack_free_b);
        write_str(s_out_buf);
    }
#endif
    free(arr);
    return 0;
#else
    diag_task_hwm_t hwms[16];
    size_t hwm_cnt = diag_stack_report(hwms, 16);
    write_str("Task Stacks (min free B, trace facility disabled):\r\n");
    for (size_t i = 0; i < hwm_cnt; i++) {
        snprintf(s_out_buf, sizeof(s_out_buf), "  %-16s %" PRIu32 "\r\n",
                 hwms[i].name, hwms[i].high_water_mark_bytes);
        write_str(s_out_buf);
    }
    return 0;
#endif
}

static struct {
    struct arg_end *end;
} s_heap_args;

static int cmd_heap_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("heap");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_heap_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_heap_args.end, argv[0]);
        return 1;
    }

    static const struct {
        const char *label;
        uint32_t caps;
    } k_regions[] = {
        { "Internal SRAM", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT },
        { "DMA SRAM",      MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL },
        { "PSRAM",         MALLOC_CAP_SPIRAM },
    };

    write_str("Region         Free(B)    MinFree(B)  Largest(B)  Frag%\r\n");
    write_str("-------------  ---------  ----------  ----------  -----\r\n");
    for (size_t i = 0; i < sizeof(k_regions) / sizeof(k_regions[0]); i++) {
        multi_heap_info_t info;
        heap_caps_get_info(&info, k_regions[i].caps);
        size_t free_b = info.total_free_bytes;
        size_t min_b = info.minimum_free_bytes;
        size_t largest = info.largest_free_block;
        unsigned frag = (free_b > 0U && largest <= free_b)
            ? (unsigned)(100U - (unsigned)((uint64_t)largest * 100ULL / (uint64_t)free_b))
            : 0U;
        snprintf(s_out_buf, sizeof(s_out_buf), "%-13s  %9u  %10u  %10u  %4u%%\r\n",
                 k_regions[i].label,
                 (unsigned)free_b,
                 (unsigned)min_b,
                 (unsigned)largest,
                 frag);
        write_str(s_out_buf);
    }
    return 0;
}

static struct {
    struct arg_str *sub;
    struct arg_str *a1;
    struct arg_str *a2;
    struct arg_end *end;
} s_nvs_args;

static bool contains_ci(const char *haystack, const char *needle)
{
    if (!haystack || !needle || !needle[0]) {
        return false;
    }
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p != '\0'; p++) {
        if (strncasecmp(p, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

static bool is_secret_nvs_key(const char *ns, const char *key)
{
    if (!key) {
        return true;
    }
    if (ns != NULL) {
        if (strcasecmp(ns, "nvs_keys") == 0) {
            return true;
        }
        if (strcasecmp(ns, "bridge_id") == 0 && contains_ci(key, "priv")) {
            return true;
        }
        if (strcasecmp(ns, "bridge_eap") == 0 &&
            (contains_ci(key, "pass") || contains_ci(key, "key") || contains_ci(key, "cert"))) {
            return true;
        }
    }
    static const char *const k_secret_substrings[] = {
        "pass", "priv", "secret", "key", "ver", "salt", "tok", "lu_user", "prev_net", "claim"
    };
    for (size_t i = 0; i < sizeof(k_secret_substrings) / sizeof(k_secret_substrings[0]); i++) {
        if (contains_ci(key, k_secret_substrings[i])) {
            return true;
        }
    }
    return false;
}

static const char *nvs_type_name(nvs_type_t type)
{
    switch (type) {
    case NVS_TYPE_U8:     return "u8";
    case NVS_TYPE_I8:     return "i8";
    case NVS_TYPE_U16:    return "u16";
    case NVS_TYPE_I16:    return "i16";
    case NVS_TYPE_U32:    return "u32";
    case NVS_TYPE_I32:    return "i32";
    case NVS_TYPE_U64:    return "u64";
    case NVS_TYPE_I64:    return "i64";
    case NVS_TYPE_STR:    return "str";
    case NVS_TYPE_BLOB:   return "blob";
    case NVS_TYPE_FLOAT:  return "float";
    case NVS_TYPE_DOUBLE: return "double";
    default:              return "?";
    }
}

static void print_nvs_entry_value(const char *ns, const char *key, nvs_type_t type)
{
    if (is_secret_nvs_key(ns, key)) {
        snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (%s) = <redacted>\r\n",
                 ns, key, nvs_type_name(type));
        write_str(s_out_buf);
        return;
    }

    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(ns, NVS_READONLY, &h);
    if (err != ESP_OK) {
        snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (%s) = <open err: %s>\r\n",
                 ns, key, nvs_type_name(type), esp_err_to_name(err));
        write_str(s_out_buf);
        return;
    }

    switch (type) {
    case NVS_TYPE_U8: {
        uint8_t v = 0;
        err = nvs_get_u8(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (u8) = %u\r\n", ns, key, (unsigned)v);
        }
        break;
    }
    case NVS_TYPE_I8: {
        int8_t v = 0;
        err = nvs_get_i8(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (i8) = %d\r\n", ns, key, (int)v);
        }
        break;
    }
    case NVS_TYPE_U16: {
        uint16_t v = 0;
        err = nvs_get_u16(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (u16) = %u\r\n", ns, key, (unsigned)v);
        }
        break;
    }
    case NVS_TYPE_I16: {
        int16_t v = 0;
        err = nvs_get_i16(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (i16) = %d\r\n", ns, key, (int)v);
        }
        break;
    }
    case NVS_TYPE_U32: {
        uint32_t v = 0;
        err = nvs_get_u32(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (u32) = %" PRIu32 "\r\n", ns, key, v);
        }
        break;
    }
    case NVS_TYPE_I32: {
        int32_t v = 0;
        err = nvs_get_i32(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (i32) = %" PRId32 "\r\n", ns, key, v);
        }
        break;
    }
    case NVS_TYPE_U64: {
        uint64_t v = 0;
        err = nvs_get_u64(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (u64) = %" PRIu64 "\r\n", ns, key, v);
        }
        break;
    }
    case NVS_TYPE_I64: {
        int64_t v = 0;
        err = nvs_get_i64(h, key, &v);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (i64) = %" PRId64 "\r\n", ns, key, v);
        }
        break;
    }
    case NVS_TYPE_STR: {
        size_t len = 0;
        err = nvs_get_str(h, key, NULL, &len);
        if (err == ESP_OK) {
            char val[256];
            char safe[256];
            if (len <= sizeof(val)) {
                err = nvs_get_str(h, key, val, &len);
                if (err == ESP_OK) {
                    (void)dks_display_sanitize(val, safe, sizeof(safe));
                    snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (str) = \"%s\"\r\n", ns, key, safe);
                }
            } else {
                snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (str) = <%u bytes>\r\n",
                         ns, key, (unsigned)(len - 1U));
            }
        }
        break;
    }
    case NVS_TYPE_BLOB: {
        size_t len = 0;
        err = nvs_get_blob(h, key, NULL, &len);
        if (err == ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (blob) = <blob %u bytes>\r\n",
                     ns, key, (unsigned)len);
        }
        break;
    }
    default:
        snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (%s) = <unsupported>\r\n",
                 ns, key, nvs_type_name(type));
        err = ESP_OK;
        break;
    }
    nvs_close(h);

    if (err != ESP_OK) {
        snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s (%s) = <err: %s>\r\n",
                 ns, key, nvs_type_name(type), esp_err_to_name(err));
    }
    write_str(s_out_buf);
}

static int cmd_nvs_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("nvs");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_nvs_args);
    if (nerrors != 0 || s_nvs_args.sub->count == 0) {
        print_nvs_usage();
        return (nerrors != 0) ? 1 : 0;
    }

    const char *sub = s_nvs_args.sub->sval[0];
    if (strcasecmp(sub, "dump") == 0) {
        if (s_nvs_args.a2->count > 0) {
            print_nvs_usage();
            return 1;
        }
        const char *ns_filter = (s_nvs_args.a1->count > 0) ? s_nvs_args.a1->sval[0] : NULL;
        nvs_iterator_t it = NULL;
        esp_err_t err = nvs_entry_find(NVS_DEFAULT_PART_NAME, ns_filter, NVS_TYPE_ANY, &it);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            write_str("(no NVS entries found)\r\n");
            return 0;
        }
        if (err != ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "error: %s\r\n", esp_err_to_name(err));
            write_str(s_out_buf);
            return 1;
        }
        size_t count = 0;
        while (err == ESP_OK) {
            nvs_entry_info_t info;
            if (nvs_entry_info(it, &info) == ESP_OK) {
                print_nvs_entry_value(info.namespace_name, info.key, info.type);
                count++;
            }
            err = nvs_entry_next(&it);
        }
        nvs_release_iterator(it);
        if (count == 0U) {
            write_str("(no NVS entries found)\r\n");
        }
        return 0;
    }

    if (strcasecmp(sub, "get") == 0) {
        if (s_nvs_args.a1->count == 0 || s_nvs_args.a2->count == 0) {
            print_nvs_usage();
            return 1;
        }
        const char *ns = s_nvs_args.a1->sval[0];
        const char *key = s_nvs_args.a2->sval[0];
        if (is_secret_nvs_key(ns, key)) {
            snprintf(s_out_buf, sizeof(s_out_buf), "%s.%s = <redacted>\r\n", ns, key);
            write_str(s_out_buf);
            return 0;
        }
        nvs_iterator_t it = NULL;
        esp_err_t err = nvs_entry_find(NVS_DEFAULT_PART_NAME, ns, NVS_TYPE_ANY, &it);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            snprintf(s_out_buf, sizeof(s_out_buf), "error: not_found: %s.%s\r\n", ns, key);
            write_str(s_out_buf);
            return 1;
        }
        if (err != ESP_OK) {
            snprintf(s_out_buf, sizeof(s_out_buf), "error: %s\r\n", esp_err_to_name(err));
            write_str(s_out_buf);
            return 1;
        }
        bool found = false;
        nvs_entry_info_t matched = {0};
        while (err == ESP_OK) {
            nvs_entry_info_t info;
            if (nvs_entry_info(it, &info) == ESP_OK && strcmp(info.key, key) == 0) {
                matched = info;
                found = true;
                break;
            }
            err = nvs_entry_next(&it);
        }
        nvs_release_iterator(it);
        if (!found) {
            snprintf(s_out_buf, sizeof(s_out_buf), "error: not_found: %s.%s\r\n", ns, key);
            write_str(s_out_buf);
            return 1;
        }
        print_nvs_entry_value(matched.namespace_name, matched.key, matched.type);
        return 0;
    }

    static const char *const k_nvs_subs[] = { "dump", "get" };
    print_unknown_subcmd("nvs", sub, k_nvs_subs, sizeof(k_nvs_subs) / sizeof(k_nvs_subs[0]));
    return 1;
}

static struct {
    struct arg_str *a1;
    struct arg_str *a2;
    struct arg_end *end;
} s_loglevel_args;

static bool parse_log_level(const char *s, esp_log_level_t *out_lvl, const char **out_name)
{
    if (!s || !out_lvl || !out_name) {
        return false;
    }
    static const struct {
        const char *name;
        esp_log_level_t lvl;
    } k_levels[] = {
        { "none",    ESP_LOG_NONE },
        { "error",   ESP_LOG_ERROR },
        { "warn",    ESP_LOG_WARN },
        { "info",    ESP_LOG_INFO },
        { "debug",   ESP_LOG_DEBUG },
        { "verbose", ESP_LOG_VERBOSE },
    };
    for (size_t i = 0; i < sizeof(k_levels) / sizeof(k_levels[0]); i++) {
        if (strcasecmp(s, k_levels[i].name) == 0) {
            *out_lvl = k_levels[i].lvl;
            *out_name = k_levels[i].name;
            return true;
        }
    }
    return false;
}

static int cmd_loglevel_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("loglevel");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_loglevel_args);
    if (nerrors != 0) {
        print_loglevel_usage();
        return 1;
    }
    if (s_loglevel_args.a1->count == 0) {
        print_loglevel_usage();
        return 0;
    }

    const char *tag = "*";
    const char *lvl_str = NULL;
    if (s_loglevel_args.a2->count == 0) {
        lvl_str = s_loglevel_args.a1->sval[0];
    } else {
        tag = s_loglevel_args.a1->sval[0];
        lvl_str = s_loglevel_args.a2->sval[0];
    }

    esp_log_level_t lvl = ESP_LOG_INFO;
    const char *norm_name = NULL;
    if (!parse_log_level(lvl_str, &lvl, &norm_name)) {
        print_loglevel_usage();
        return 1;
    }

    esp_log_level_set(tag, lvl);
    snprintf(s_out_buf, sizeof(s_out_buf), "Log level for \"%s\" set to %s.\r\n", tag, norm_name);
    write_str(s_out_buf);
    return 0;
}


#ifdef CONFIG_DKS_ENABLE_WIRELESS
static struct {
    struct arg_str *sub;
    struct arg_end *end;
} s_ble_args;

static int cmd_ble_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_ble_usage();
        return 0;
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_ble_args);
    if (nerrors != 0) {
        print_ble_usage();
        return 1;
    }
    if (s_ble_args.sub->count == 0 || strcasecmp(s_ble_args.sub->sval[0], "status") == 0) {
        snprintf(s_out_buf, sizeof(s_out_buf),
                 "BLE provisioning: %s\r\n",
                 prov_ble_is_running() ? "active" : "stopped");
        write_str(s_out_buf);
        return 0;
    }
    const char *sub = s_ble_args.sub->sval[0];
    if (strcasecmp(sub, "start") == 0) {
        dks_bt_manual_result_t r = prov_mgr_ble_manual_start();
        if (r == DKS_BT_MANUAL_STARTED) {
            write_str("BLE provisioning started (offline recovery).\r\n");
        } else if (r == DKS_BT_MANUAL_IGNORED_UNLINKED) {
            write_str("BLE provisioning is already active (unlinked).\r\n");
        } else {
            write_str("BLE offline recovery ignored (bridge is connected to server).\r\n");
        }
        return 0;
    }
    if (strcasecmp(sub, "stop") == 0) {
        prov_ble_stop();
        write_str("BLE provisioning stopped.\r\n");
        return 0;
    }
    static const char *const k_ble_subs[] = { "status", "start", "stop" };
    print_unknown_subcmd("ble", sub, k_ble_subs, sizeof(k_ble_subs) / sizeof(k_ble_subs[0]));
    return 1;
}
#endif

static struct {
    struct arg_end *end;
} s_restart_args;

static int cmd_restart_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("restart");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_restart_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_restart_args.end, argv[0]);
        return 1;
    }
    dks_restart_action_t act = dks_restart_gate_check(DKS_RESTART_COMMAND);
    if (act != DKS_RESTART_PROCEED) {
        print_restart_refusal(act);
        return 1;
    }
    write_str("Restarting.\r\n");
    (void)dks_restart(DKS_RESTART_REASON_CONSOLE_CMD, DKS_RESTART_COMMAND);
    return 0;
}

static struct {
    struct arg_lit *yes;
    struct arg_end *end;
} s_reset_settings_args;

static int cmd_reset_settings_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("reset-settings");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_reset_settings_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_reset_settings_args.end, argv[0]);
        return 1;
    }

    dks_restart_action_t act = dks_restart_gate_check(DKS_RESTART_LOCAL_RESET);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
        print_restart_refusal(act);
        return 1;
    }

    if (s_reset_settings_args.yes->count == 0) {
        (void)log_ring_set_dialog_active(true);
        write_str("Type RESET within 60s to wipe settings: ");
        bool ok = read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, true, false);
        uint32_t held = log_ring_set_dialog_active(false);
        if (held > 0U) {
            snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
            write_str(s_out_buf);
        }
        if (!ok || strcmp(s_prompt_buf, "RESET") != 0) {
            mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
            write_str("Cancelled.\r\n");
            return 0;
        }
        mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
    }

    act = dks_restart_gate_check(DKS_RESTART_LOCAL_RESET);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
        print_restart_refusal(act);
        return 1;
    }
    write_str("Wiping settings and restarting...\r\n");
    (void)dks_restart_with_hook(DKS_RESTART_REASON_RESET_SETTINGS,
                                DKS_RESTART_LOCAL_RESET,
                                console_reset_settings_hook);
    return 0;
}

static struct {
    struct arg_lit *yes;
    struct arg_end *end;
} s_factory_reset_args;

static int cmd_factory_reset_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("factory-reset");
    }
    int nerrors = arg_parse(argc, argv, (void **)&s_factory_reset_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, s_factory_reset_args.end, argv[0]);
        return 1;
    }

    dks_restart_action_t act = dks_restart_gate_check(DKS_RESTART_LOCAL_RESET);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
        print_restart_refusal(act);
        return 1;
    }

    if (strcmp(device_identity_get_key_source(), "ecdsa_efuse") == 0) {
        write_str("Note: hardware eFuse identity (BLOCK_KEY5) is permanent and will be preserved.\r\n");
    }

    if (s_factory_reset_args.yes->count == 0) {
        (void)log_ring_set_dialog_active(true);
        write_str("Type FACTORY-RESET within 60s to wipe all NVS data: ");
        bool ok = read_prompt_line(s_prompt_buf, sizeof(s_prompt_buf), CONSOLE_PROMPT_MS, true, false);
        uint32_t held = log_ring_set_dialog_active(false);
        if (held > 0U) {
            snprintf(s_out_buf, sizeof(s_out_buf), "(%" PRIu32 " log lines held)\r\n", held);
            write_str(s_out_buf);
        }
        if (!ok || strcmp(s_prompt_buf, "FACTORY-RESET") != 0) {
            mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
            write_str("Cancelled.\r\n");
            return 0;
        }
        mbedtls_platform_zeroize(s_prompt_buf, sizeof(s_prompt_buf));
    }

    act = dks_restart_gate_check(DKS_RESTART_LOCAL_RESET);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
        print_restart_refusal(act);
        return 1;
    }
    write_str("Factory resetting and restarting...\r\n");
    (void)dks_restart_with_hook(DKS_RESTART_REASON_FACTORY_RESET,
                                DKS_RESTART_LOCAL_RESET,
                                console_factory_reset_hook);
    return 0;
}


static struct {
    struct arg_end *end;
} s_uptime_args;

static int cmd_uptime_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        return print_help_for("uptime");
    }
    if (arg_parse(argc, argv, (void **)&s_uptime_args) != 0) {
        arg_print_errors(stderr, s_uptime_args.end, argv[0]);
        return 1;
    }
    uint64_t up = (uint64_t)(esp_timer_get_time() / 1000000LL);
    int64_t now = (int64_t)time(NULL);
    char utc_buf[36];
    char local_buf[48];
    format_utc_time(now, utc_buf, sizeof(utc_buf));
    format_local_time(now, local_buf, sizeof(local_buf));
    diag_heap_info_t heap;
    diag_heap(&heap);
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Uptime:       %" PRIu64 "d %" PRIu64 "h %" PRIu64 "m %" PRIu64 "s\r\n"
             "Local Time:   %s\r\n"
             "UTC Time:     %s\r\n"
             "Reset Reason: %s\r\n"
             "Heap Int:     free=%u B\r\n"
             "Heap PSRAM:   free=%u B\r\n",
             up / 86400ULL, (up % 86400ULL) / 3600ULL, (up % 3600ULL) / 60ULL, up % 60ULL,
             local_buf, utc_buf, diag_reset_reason(),
             (unsigned)heap.internal_free_bytes, (unsigned)heap.spiram_free_bytes);
    write_str(s_out_buf);
    return 0;
}


static struct {
    struct arg_str *sub;
    struct arg_str *what;
    struct arg_end *end;
} s_ota_args;

static void format_ota_bar(char *bar, size_t bar_cap, uint8_t pct)
{
    const size_t width = 28U;
    if (bar_cap <= width) {
        if (bar_cap > 0U) {
            bar[0] = '\0';
        }
        return;
    }
    size_t filled = ((size_t)(pct > 100U ? 100U : pct) * width) / 100U;
    for (size_t i = 0; i < width; i++) {
        bar[i] = (i < filled) ? '#' : '.';
    }
    bar[width] = '\0';
}

static void console_watch_ota_progress(bool wait_for_start)
{
    ota_status_t st;
    ota_mgr_get_status(&st);

    log_ring_set_dialog_active(true);
    if (wait_for_start && !ota_mgr_is_active()) {
        int64_t wait_end_us = esp_timer_get_time() + 5000000LL;
        while (!ota_mgr_is_active() && esp_timer_get_time() < wait_end_us) {
            (void)esp_task_wdt_reset();
            uint8_t ch = 0;
            if (uart_read_bytes(CONSOLE_UART, &ch, 1, pdMS_TO_TICKS(100)) == 1 &&
                (ch == 0x03U || ch == 'q' || ch == 'Q')) {
                write_str("\r\nDetached — OTA continues in background.\r\n");
                log_ring_set_dialog_active(false);
                return;
            }
        }
    }

    if (!ota_mgr_is_active()) {
        ota_mgr_get_status(&st);
        if (st.has_last_result && !st.last_ok) {
            snprintf(s_out_buf, sizeof(s_out_buf), "OTA failed: %s\r\n", st.last_error);
            write_str(s_out_buf);
        } else {
            write_str("No OTA update in progress.\r\n");
        }
        log_ring_set_dialog_active(false);
        return;
    }

    write_str("Watching OTA progress (press Ctrl-C or q to detach)...\r\n");
    char bar[32];
    bool detached = false;
    while (true) {
        (void)esp_task_wdt_reset();
        ota_mgr_get_status(&st);
        bool active = ota_mgr_is_active();
        uint8_t pct = (strcmp(st.state, "rebooting") == 0) ? 100U : st.percent;
        format_ota_bar(bar, sizeof(bar), pct);
        uint32_t cur_kb = st.bytes_written / 1024U;
        uint32_t tot_kb = st.total_bytes / 1024U;
        if (tot_kb > 0U) {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "\r\x1b[2KOTA v%s [%s] %3u%% (%" PRIu32 "/%" PRIu32 " KB) %s",
                     st.version[0] ? st.version : "?", bar, (unsigned)pct,
                     cur_kb, tot_kb, st.state);
        } else {
            snprintf(s_out_buf, sizeof(s_out_buf),
                     "\r\x1b[2KOTA v%s [%s] %3u%% (%" PRIu32 " KB) %s",
                     st.version[0] ? st.version : "?", bar, (unsigned)pct,
                     cur_kb, st.state);
        }
        write_str(s_out_buf);

        if (strcmp(st.state, "rebooting") == 0) {
            write_str("\r\nOTA verified — restarting...\r\n");
            break;
        }
        if (!active) {
            write_str("\r\n");
            if (st.has_last_result) {
                snprintf(s_out_buf, sizeof(s_out_buf), "OTA %s%s%s\r\n",
                         st.last_ok ? "complete" : "failed",
                         st.last_ok ? "" : ": ", st.last_ok ? "" : st.last_error);
                write_str(s_out_buf);
            }
            break;
        }

        uint8_t ch = 0;
        if (uart_read_bytes(CONSOLE_UART, &ch, 1, pdMS_TO_TICKS(120)) == 1 &&
            (ch == 0x03U || ch == 'q' || ch == 'Q')) {
            detached = true;
            write_str("\r\nDetached — OTA continues in background (run \"ota watch\" to reattach).\r\n");
            break;
        }
    }
    (void)detached;
    log_ring_set_dialog_active(false);
}

static void cmd_ota_status(void)
{
    ota_status_t st;
    ota_mgr_get_status(&st);
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t img = ESP_OTA_IMG_UNDEFINED;
    if (run != NULL) {
        (void)esp_ota_get_state_partition(run, &img);
    }
    const char *img_s = (img == ESP_OTA_IMG_NEW) ? "new" :
                        (img == ESP_OTA_IMG_PENDING_VERIFY) ? "pending_verify" :
                        (img == ESP_OTA_IMG_VALID) ? "valid" :
                        (img == ESP_OTA_IMG_INVALID) ? "invalid" :
                        (img == ESP_OTA_IMG_ABORTED) ? "aborted" : "undefined";
    snprintf(s_out_buf, sizeof(s_out_buf),
             "Firmware:   v%s\r\n"
             "Variant:    %s\r\n"
             "Partition:  %s\r\n"
             "Image:      %s%s\r\n"
             "OTA state:  %s",
             esp_app_get_description()->version, CONFIG_DKS_BOARD_VARIANT,
             run ? run->label : "?", img_s,
             ota_mgr_is_pending_verify() ? " (rollback pending)" : "",
             st.state);
    write_str(s_out_buf);
    if (st.has_release) {
        char bar[32];
        format_ota_bar(bar, sizeof(bar), st.percent);
        snprintf(s_out_buf, sizeof(s_out_buf), " v%s [%s] %u%% (%" PRIu32 "/%" PRIu32 " KB)",
                 st.version, bar, (unsigned)st.percent,
                 st.bytes_written / 1024U, st.total_bytes / 1024U);
        write_str(s_out_buf);
    }
    write_str("\r\n");
    if (st.has_last_result) {
        snprintf(s_out_buf, sizeof(s_out_buf), "Last OTA:   %s%s%s\r\n",
                 st.last_ok ? "ok" : "failed",
                 st.last_ok ? "" : ": ", st.last_ok ? "" : st.last_error);
        write_str(s_out_buf);
    }
}

static int cmd_ota_fn(int argc, char **argv)
{
    if (has_help_flag(argc, argv)) {
        print_ota_usage();
        return 0;
    }
    if (arg_parse(argc, argv, (void **)&s_ota_args) != 0) {
        print_ota_usage();
        return 1;
    }
    if (s_ota_args.sub->count == 0 || (strcasecmp(s_ota_args.sub->sval[0], "status") == 0 &&
                                      s_ota_args.what->count == 0)) {
        cmd_ota_status();
        return 0;
    }
    const char *sub = s_ota_args.sub->sval[0];
    if (strcasecmp(sub, "watch") == 0 && s_ota_args.what->count == 0) {
        console_watch_ota_progress(false);
        return 0;
    }
    if (strcasecmp(sub, "update") == 0) {
        if (s_ota_args.what->count != 1) {
            print_ota_usage();
            return 1;
        }
        if (ota_mgr_is_active()) {
            write_str("error: ota_busy: an OTA update is already in progress. Run \"ota watch\" or \"ota status\" to monitor it.\r\n");
            return 1;
        }
        const char *ver = s_ota_args.what->sval[0];
        if (strcasecmp(ver, "latest") == 0) {
            ver = "latest";
        }
        char msg[96];
        write_str("Requesting OTA from server (up to 5 s)...\r\n");
        esp_err_t err = ws_bridge_request_ota(ver, msg, sizeof(msg));
        snprintf(s_out_buf, sizeof(s_out_buf), "%s%s\r\n", (err == ESP_OK) ? "" : "error: ota_request: ", msg);
        write_str(s_out_buf);
        if (err == ESP_OK) {
            console_watch_ota_progress(true);
            return 0;
        }
        return 1;
    }
    static const char *const k_ota_subs[] = { "status", "update", "watch" };
    print_unknown_subcmd("ota", sub, k_ota_subs, sizeof(k_ota_subs) / sizeof(k_ota_subs[0]));
    return 1;
}


static const dks_cmd_desc_t k_diag_cmds[] = {
    { "id",             "System",      "Show bridge ID, variant, key source, and claim code", print_id_usage,             cmd_id_fn,             &s_id_args,             false },
    { "claim-code",     "System",      "Show device claim code",                              print_claim_code_usage,     cmd_claim_code_fn,     &s_claim_args,          false },
    { "status",         "System",      "System, network, serial, and radio summary",          print_status_usage,         cmd_status_fn,         &s_status_args,         false },
    { "uptime",         "System",      "Uptime, clock, reset reason, and free memory",        print_uptime_usage,         cmd_uptime_fn,         &s_uptime_args,         false },
    { "diag",           "Diagnostics", "Heap, stack, security, and crash diagnostics",        print_diag_usage,           cmd_diag_fn,           &s_diag_args,           false },
    { "tasks",          "Diagnostics", "FreeRTOS task states, priorities, and stack free",    print_tasks_usage,          cmd_tasks_fn,          &s_tasks_args,          false },
    { "heap",           "Diagnostics", "Internal, DMA, and PSRAM heap breakdown",             print_heap_usage,           cmd_heap_fn,           &s_heap_args,           false },
    { "nvs",            "Diagnostics", "Dump or get NVS entries (secrets redacted)",          print_nvs_usage,            cmd_nvs_fn,            &s_nvs_args,            false },
    { "loglevel",       "Diagnostics", "Set runtime ESP_LOG level per tag or *",              print_loglevel_usage,       cmd_loglevel_fn,       &s_loglevel_args,       false },
    { "logs",           "Diagnostics", "Print buffered console and system logs",              print_logs_usage,           cmd_logs_fn,           &s_logs_args,           false },
    { "log",            "Diagnostics", "Enable or disable live log output on UART0",          print_log_usage,            cmd_log_fn,            &s_log_args,            false },
    { "ota",            "Maintenance", "Firmware version and OTA updates",                    print_ota_usage,            cmd_ota_fn,            &s_ota_args,            false },
#ifdef CONFIG_DKS_ENABLE_WIRELESS
    { "ble",            "Network",     "Offline BLE provisioning control",                    print_ble_usage,            cmd_ble_fn,            &s_ble_args,            true  },
#endif
    { "restart",        "Maintenance", "Reboot the bridge",                                   print_restart_usage,        cmd_restart_fn,        &s_restart_args,        false },
    { "reset-settings", "Maintenance", "Wipe NVS settings (keeps identity)",                  print_reset_settings_usage, cmd_reset_settings_fn, &s_reset_settings_args, false },
    { "factory-reset",  "Maintenance", "Wipe all NVS data",                                   print_factory_reset_usage,  cmd_factory_reset_fn,  &s_factory_reset_args,  false },
};

void console_diag_register_commands(void)
{
    s_id_args.end = arg_end(1);
    s_claim_args.end = arg_end(1);
    s_status_args.end = arg_end(1);
    s_diag_args.end = arg_end(1);
    s_tasks_args.end = arg_end(1);
    s_heap_args.end = arg_end(1);

    s_nvs_args.sub = arg_str0(NULL, NULL, "<dump|get>", "Subcommand");
    s_nvs_args.a1 = arg_str0(NULL, NULL, "[namespace]", "NVS namespace");
    s_nvs_args.a2 = arg_str0(NULL, NULL, "[key]", "NVS key");
    s_nvs_args.end = arg_end(2);

    s_loglevel_args.a1 = arg_str0(NULL, NULL, "[tag|level]", "Log tag or level");
    s_loglevel_args.a2 = arg_str0(NULL, NULL, "[level]", "Log level");
    s_loglevel_args.end = arg_end(2);

    s_logs_args.end = arg_end(1);

    s_log_args.mode = arg_str1(NULL, NULL, "<on|off>", "Enable or disable UART0 live log output");
    s_log_args.end = arg_end(1);

    s_uptime_args.end = arg_end(1);

    s_ota_args.sub = arg_str0(NULL, NULL, "<status|update>", "Subcommand");
    s_ota_args.what = arg_str0(NULL, NULL, "[latest|version]", "Release to install");
    s_ota_args.end = arg_end(2);

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    s_ble_args.sub = arg_str0(NULL, NULL, "<start|stop>", "Subcommand");
    s_ble_args.end = arg_end(1);
#endif

    s_restart_args.end = arg_end(1);

    s_reset_settings_args.yes = arg_lit0("y", "yes", "Skip confirmation prompt");
    s_reset_settings_args.end = arg_end(1);

    s_factory_reset_args.yes = arg_lit0("y", "yes", "Skip confirmation prompt");
    s_factory_reset_args.end = arg_end(1);

    for (size_t i = 0; i < sizeof(k_diag_cmds) / sizeof(k_diag_cmds[0]); i++) {
        console_register_cmd(&k_diag_cmds[i]);
    }
}

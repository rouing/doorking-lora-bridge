#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sdkconfig.h"
#include "admin.h"
#include "bridge_proto.h"
#include "clock_trust.h"
#include "config_store.h"
#include "console.h"
#include "device_identity.h"
#include "diag.h"
#include "dks_nvs_policy.h"
#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_efuse.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "eth_mgr.h"
#include "ext_led.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "log_ring.h"
#include "mbedtls/platform_util.h"
#include "mdns.h"
#include "net_watchdog.h"
#include "nvs_flash.h"
#include "ota_mgr.h"
#include "prov_http.h"
#include "prov_mgr.h"
#include "radio_txn.h"
#include "sec2_mgr.h"
#include "syslog_sink.h"
#ifdef CONFIG_DKS_ENABLE_WIRELESS
#include "prov_ble.h"
#endif
#if defined(CONFIG_DKS_C6_AUTO_OTA) && CONFIG_DKS_C6_AUTO_OTA
#include "c6_ota.h"
#endif
#include "restart_gate.h"
#include "usb_serial_host.h"
#include "wifi_mgr.h"
#include "ws_bridge.h"

#ifdef CONFIG_DKS_ENABLE_WIRELESS
#include "esp_hosted_bt_host_stack.h"
#endif

/* Compile-time reserved GPIO guard for optional external button / LED (C-18, C-30) */
#define DKS_GPIO_IS_RMII(g) \
    ((g) == 28 || (g) == 29 || (g) == 30 || (g) == 31 || \
     (g) == 34 || (g) == 35 || (g) == 49 || (g) == 50 || \
     (g) == 51 || (g) == 52)
#define DKS_GPIO_IS_UART0(g) ((g) == 37 || (g) == 38)
#define DKS_GPIO_IS_STRAP(g) ((g) >= 34 && (g) <= 38)
#define DKS_GPIO_IS_BOARD_WIRED(g) \
    ((g) == 0 || (g) == 1 || ((g) >= 24 && (g) <= 27) || (g) == 45 || (g) == 53)
#ifdef CONFIG_DKS_ENABLE_WIRELESS
#define DKS_GPIO_IS_HOSTED(g) \
    ((g) == 6 || ((g) >= 14 && (g) <= 19) || (g) == 54)
#else
#define DKS_GPIO_IS_HOSTED(g) (0)
#endif
#define DKS_GPIO_IS_RESERVED(g) \
    (DKS_GPIO_IS_RMII(g) || DKS_GPIO_IS_UART0(g) || DKS_GPIO_IS_STRAP(g) || \
     DKS_GPIO_IS_BOARD_WIRED(g) || DKS_GPIO_IS_HOSTED(g))

#if defined(CONFIG_DKS_EXT_BTN_GPIO) && (CONFIG_DKS_EXT_BTN_GPIO >= 0)
#if DKS_GPIO_IS_RESERVED(CONFIG_DKS_EXT_BTN_GPIO)
#error "CONFIG_DKS_EXT_BTN_GPIO conflicts with reserved RMII/UART0/strapping/board/Hosted GPIO"
#endif
#endif

#if defined(CONFIG_DKS_EXT_LED_GPIO) && (CONFIG_DKS_EXT_LED_GPIO >= 0)
#if DKS_GPIO_IS_RESERVED(CONFIG_DKS_EXT_LED_GPIO)
#error "CONFIG_DKS_EXT_LED_GPIO conflicts with reserved RMII/UART0/strapping/board/Hosted GPIO"
#endif
#endif

#if defined(CONFIG_DKS_EXT_BTN_GPIO) && defined(CONFIG_DKS_EXT_LED_GPIO) && \
    (CONFIG_DKS_EXT_BTN_GPIO >= 0) && (CONFIG_DKS_EXT_LED_GPIO >= 0) && \
    (CONFIG_DKS_EXT_BTN_GPIO == CONFIG_DKS_EXT_LED_GPIO)
#error "CONFIG_DKS_EXT_BTN_GPIO and CONFIG_DKS_EXT_LED_GPIO must not use the same GPIO"
#endif

static const char *TAG = "main";

#if CONFIG_DKS_EXT_BTN_GPIO >= 0
#define SUPERVISOR_TICK_MS        100  /* button sampling needs 100 ms resolution */
#else
#define SUPERVISOR_TICK_MS        1000 /* no button: fewer idle wakeups */
#endif
#define WDT_FEED_TICKS            (500 / SUPERVISOR_TICK_MS > 0 ? 500 / SUPERVISOR_TICK_MS : 1) /* ~500 ms (1 tick at 1 s) */
#define RECOVERY_CHECK_TICKS      (1000 / SUPERVISOR_TICK_MS) /* once per second */
#if CONFIG_DKS_EXT_BTN_GPIO >= 0
#define PROV_SHORT_MIN_TICKS      1   /* 1 * 100 ms = 100 ms */
#define PROV_SHORT_MAX_TICKS      20  /* 20 * 100 ms = 2000 ms */
#define SETTINGS_RESET_HOLD_TICKS 50  /* 50 * 100 ms = 5 s */
#define FULL_KEY_RESET_HOLD_TICKS 150 /* 150 * 100 ms = 15 s */
#endif

static dks_nvs_key_err_t map_key_err(esp_err_t err)
{
    switch (err) {
    case ESP_OK:
        return DKS_NVS_KEY_ERR_OK;
    case ESP_ERR_NVS_KEYS_NOT_INITIALIZED:
        return DKS_NVS_KEY_ERR_NOT_INITIALIZED;
    case ESP_ERR_NVS_CORRUPT_KEY_PART:
        return DKS_NVS_KEY_ERR_CORRUPT_KEY_PART;
    default:
        return DKS_NVS_KEY_ERR_OTHER;
    }
}

static dks_nvs_mount_err_t map_mount_err(esp_err_t err)
{
    switch (err) {
    case ESP_OK:
        return DKS_NVS_MOUNT_ERR_OK;
    case ESP_ERR_NVS_NO_FREE_PAGES:
        return DKS_NVS_MOUNT_ERR_NO_FREE_PAGES;
    case ESP_ERR_NVS_NEW_VERSION_FOUND:
        return DKS_NVS_MOUNT_ERR_NEW_VERSION_FOUND;
    default:
        return DKS_NVS_MOUNT_ERR_OTHER;
    }
}

/*
 * Runtime NVS initialization (G-11 / C-16 / C-28):
 * - Locked production (flash encryption enabled): uses flash-encrypted nvs_keys +
 *   nvs_flash_secure_init_partition("nvs", &sec_cfg).
 * - Unlocked bench (flash encryption disabled): uses plain nvs_flash_init_partition("nvs")
 *   with 0 eFuses burned.
 * Stock default NVS init is never called.
 */
static void dks_nvs_init(void)
{
    nvs_sec_cfg_t sec_cfg;
    memset(&sec_cfg, 0, sizeof(sec_cfg));

    bool flash_enc = esp_efuse_is_flash_encryption_enabled();
    if (flash_enc) {
        const esp_partition_t *keys_part = esp_partition_find_first(
            ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS_KEYS, NULL);
        dks_nvs_key_err_t kerr = keys_part
            ? map_key_err(nvs_flash_read_security_cfg(keys_part, &sec_cfg))
            : DKS_NVS_KEY_ERR_PART_MISSING;
        dks_nvs_key_action_t kact = dks_nvs_policy_on_key_read(kerr);

        esp_err_t key_res = ESP_OK;
        if (kact == DKS_NVS_KEY_ACT_ERASE_NVS_AND_GENERATE_KEYS) {
            ESP_LOGW(TAG, "Initializing/regenerating nvs_keys (err=%d); erasing nvs first", (int)kerr);
            /* Always erase nvs before generating keys so no stale plaintext remains (C-2);
             * nvs_flash_generate_keys() erases keys_part internally before writing. */
            key_res = nvs_flash_erase_partition(NVS_DEFAULT_PART_NAME);
            if (key_res == ESP_OK) {
                device_identity_note_nvs_erased();
                key_res = nvs_flash_generate_keys(keys_part, &sec_cfg);
            }
        } else if (kact == DKS_NVS_KEY_ACT_RESTART) {
            ESP_LOGE(TAG, "Unrecoverable nvs_keys error (%d); restarting", (int)kerr);
            mbedtls_platform_zeroize(&sec_cfg, sizeof(sec_cfg));
            (void)dks_restart(DKS_RESTART_REASON_RESET_SETTINGS, DKS_RESTART_LOCAL_RESET);
        }

        if (key_res != ESP_OK) {
            ESP_LOGE(TAG, "nvs_keys setup failed (%s); restarting", esp_err_to_name(key_res));
            mbedtls_platform_zeroize(&sec_cfg, sizeof(sec_cfg));
            (void)dks_restart(DKS_RESTART_REASON_RESET_SETTINGS, DKS_RESTART_LOCAL_RESET);
        }
    }

    for (uint8_t attempt = 0; attempt < 2U; attempt++) {
        esp_err_t err = flash_enc
            ? nvs_flash_secure_init_partition(NVS_DEFAULT_PART_NAME, &sec_cfg)
            : nvs_flash_init_partition(NVS_DEFAULT_PART_NAME);
        dks_nvs_mount_action_t act = dks_nvs_policy_on_mount(map_mount_err(err), attempt);
        if (act == DKS_NVS_MOUNT_ACT_OK) {
            mbedtls_platform_zeroize(&sec_cfg, sizeof(sec_cfg));
            return;
        }
        if (act == DKS_NVS_MOUNT_ACT_ERASE_NVS_AND_RETRY) {
            ESP_LOGW(TAG, "Erasing NVS partition (%s) and retrying mount", esp_err_to_name(err));
            esp_err_t erase_err = nvs_flash_erase_partition(NVS_DEFAULT_PART_NAME);
            if (erase_err != ESP_OK) {
                ESP_LOGE(TAG, "nvs_flash_erase_partition failed (%s); restarting",
                         esp_err_to_name(erase_err));
                mbedtls_platform_zeroize(&sec_cfg, sizeof(sec_cfg));
                (void)dks_restart(DKS_RESTART_REASON_RESET_SETTINGS, DKS_RESTART_LOCAL_RESET);
            }
            device_identity_note_nvs_erased();
            continue;
        }
        ESP_LOGE(TAG, "NVS mount failed (%s, attempt=%u); restarting",
                 esp_err_to_name(err), (unsigned)attempt);
        mbedtls_platform_zeroize(&sec_cfg, sizeof(sec_cfg));
        (void)dks_restart(DKS_RESTART_REASON_RESET_SETTINGS, DKS_RESTART_LOCAL_RESET);
    }
}

static void init_mdns(const bridge_config_t *cfg)
{
    if (cfg && !cfg->mdns_enabled) {
        ESP_LOGI(TAG, "mDNS disabled by configuration");
        return;
    }

    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_init failed: %s", esp_err_to_name(err));
        return;
    }

    const char *host = (cfg && cfg->mdns_hostname[0] != '\0')
        ? cfg->mdns_hostname
        : ((cfg && cfg->hostname[0] != '\0') ? cfg->hostname : CONFIG_DEFAULT_HOSTNAME);
    err = mdns_hostname_set(host);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_hostname_set(%s) failed: %s", host, esp_err_to_name(err));
    }

    char suffix[5];
    device_identity_get_short_suffix(suffix);
    char inst_name[24];
    snprintf(inst_name, sizeof(inst_name), "DKS-Bridge-%s", suffix);

    err = mdns_instance_name_set(inst_name);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_instance_name_set failed: %s", esp_err_to_name(err));
    }

    err = mdns_service_add(inst_name, "_http", "_tcp", 80, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_service_add(_http._tcp) failed: %s", esp_err_to_name(err));
    }

    mdns_txt_item_t bridge_txt[] = {
        { "id", device_identity_get_id() },
        { "fw", esp_app_get_description()->version },
        { "variant", CONFIG_DKS_BOARD_VARIANT },
    };
    err = mdns_service_add(inst_name, "_dks-bridge", "_tcp", 80,
                           bridge_txt, sizeof(bridge_txt) / sizeof(bridge_txt[0]));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_service_add(_dks-bridge._tcp) failed: %s", esp_err_to_name(err));
    }

    ESP_LOGI(TAG, "mDNS initialized: http://%s.local (%s, _http._tcp + _dks-bridge._tcp)",
             host, inst_name);
}

#if CONFIG_DKS_EXT_BTN_GPIO >= 0
static void settings_reset_hook(void)
{
    (void)config_store_reset();
    ws_bridge_zeroize_claim_code();
    ws_bridge_clear_rtc_backoff();
}

static void factory_reset_hook(void)
{
    (void)config_store_reset();
    (void)device_identity_wipe_for_factory_key_reset();
    ws_bridge_zeroize_claim_code();
    ws_bridge_clear_rtc_backoff();
}
#endif

static void supervisor_task(void *arg)
{
    (void)arg;

#if CONFIG_DKS_EXT_BTN_GPIO >= 0
    const gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << CONFIG_DKS_EXT_BTN_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t gpio_err = gpio_config(&btn_cfg);
    if (gpio_err != ESP_OK) {
        ESP_LOGW(TAG, "External button GPIO%d config failed: %s",
                 CONFIG_DKS_EXT_BTN_GPIO, esp_err_to_name(gpio_err));
    }
    uint32_t btn_hold_ticks = 0;
#endif

    esp_err_t wdt_err = esp_task_wdt_add(NULL);
    if (wdt_err != ESP_OK) {
        ESP_LOGW(TAG, "esp_task_wdt_add failed: %s", esp_err_to_name(wdt_err));
    }

    uint32_t wdt_ticks = 0;
    uint32_t recovery_check_ticks = 0;
    int64_t disconn_start_us = 0;

    TickType_t last_wake = xTaskGetTickCount();
    while (true) {
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(SUPERVISOR_TICK_MS));

        if (++wdt_ticks >= WDT_FEED_TICKS) {
            wdt_ticks = 0;
            if (wdt_err == ESP_OK) {
                (void)esp_task_wdt_reset();
            }
        }

#if CONFIG_DKS_EXT_BTN_GPIO >= 0
        if (gpio_get_level(CONFIG_DKS_EXT_BTN_GPIO) == 0) {
            btn_hold_ticks++;
            if (btn_hold_ticks >= FULL_KEY_RESET_HOLD_TICKS) {
                ESP_LOGW(TAG, "Full factory reset triggered via external button");
                (void)dks_restart_with_hook(DKS_RESTART_REASON_FACTORY_RESET,
                                            DKS_RESTART_LOCAL_RESET,
                                            factory_reset_hook);
            } else if (btn_hold_ticks == SETTINGS_RESET_HOLD_TICKS) {
                ESP_LOGW(TAG, "External button held >= 5s: release before 15s for settings wipe");
            }
        } else {
            if (btn_hold_ticks >= SETTINGS_RESET_HOLD_TICKS && btn_hold_ticks < FULL_KEY_RESET_HOLD_TICKS) {
                ESP_LOGW(TAG, "Settings reset triggered via external button");
                (void)dks_restart_with_hook(DKS_RESTART_REASON_RESET_SETTINGS,
                                            DKS_RESTART_LOCAL_RESET,
                                            settings_reset_hook);
            } else if (btn_hold_ticks >= PROV_SHORT_MIN_TICKS && btn_hold_ticks <= PROV_SHORT_MAX_TICKS) {
                ESP_LOGI(TAG, "External button short press detected; kicking reconnect");
                ws_bridge_note_button_press();
                (void)prov_mgr_ble_manual_start();
            }
            btn_hold_ticks = 0;
        }
#endif

        /* Auto-recovery check once per second (never armed during a mandated wait) */
        if (++recovery_check_ticks >= RECOVERY_CHECK_TICKS) {
            recovery_check_ticks = 0;

            uint64_t up_s = (uint64_t)(esp_timer_get_time() / 1000000LL);
            sec2_mgr_tick(up_s);
            prov_mgr_bt_tick(up_s);
            ota_mgr_tick_rollback();

            if (!ws_bridge_is_session_active()) {
                diag_poll_pending_erase();
            }

            config_store_poll_commit_retry();

            bool reverted = false;
            if (config_store_revert_trial_if_due(esp_timer_get_time() / 1000000LL, &reverted) == ESP_OK &&
                reverted) {
                ESP_LOGW(TAG, "Trial period (300s) expired without welcome; reverted config and restarting");
                (void)dks_restart(DKS_RESTART_REASON_TRIAL_REVERT, DKS_RESTART_TIMER);
            }

            bridge_config_t cfg;
            eth_status_t eth;
            ws_bridge_status_t ws;

            config_store_get(&cfg);
            eth_mgr_get_status(&eth);
            ws_bridge_get_status(&ws);

            bool ws_configured = (cfg.server_url[0] != '\0');
#ifdef CONFIG_DKS_ENABLE_WIRELESS
            bool net_expected = eth.link_up || (cfg.wifi_ssid[0] != '\0');
#else
            bool net_expected = eth.link_up;
#endif

            if (ws.connected || !ws_configured || !net_expected || ws_bridge_is_mandated_wait()) {
                disconn_start_us = 0;
            } else {
                int64_t now_us = esp_timer_get_time();
                if (disconn_start_us == 0) {
                    disconn_start_us = now_us;
                } else if ((now_us - disconn_start_us) >= (int64_t)BRIDGE_AUTO_RECOVERY_S * 1000000LL) {
                    ESP_LOGW(TAG,
                             "WebSocket continuously disconnected for >= %ds; triggering auto-recovery reboot",
                             BRIDGE_AUTO_RECOVERY_S);
                    if (dks_restart(DKS_RESTART_REASON_AUTO_RECOVERY, DKS_RESTART_TIMER) == ESP_OK) {
                        disconn_start_us = 0;
                    }
                }
            }
        }
    }
}

void app_main(void)
{
    (void)log_ring_init();

    dks_nvs_init();
    diag_init();

    ESP_ERROR_CHECK(device_identity_init());

    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    unsigned chip_major = (unsigned)(chip_info.revision / 100U);
    unsigned chip_minor = (unsigned)(chip_info.revision % 100U);
    const char *fw_ver = esp_app_get_description()->version;
    const char *key_src = device_identity_get_key_source();
    const char *id_reason_str = device_identity_get_init_reason_str();
    device_identity_init_reason_t id_reason = device_identity_get_init_reason();
    const char *id = device_identity_get_id();

    printf("\nDKS RS-232 USB Bridge v%s (boardVariant=%s, chipRev=%u.%u, keySource=%s, idReason=%s)\n",
           fw_ver, CONFIG_DKS_BOARD_VARIANT, chip_major, chip_minor, key_src, id_reason_str);
    if (strlen(id) == DEVICE_ID_HEX_LEN) {
        printf("Bridge ID: %.4s-%.4s-%.4s-%.4s\n", id, id + 4, id + 8, id + 12);
        ESP_LOGI(TAG, "Bridge ID: %.4s-%.4s-%.4s-%.4s (variant=%s rev=%u.%u key=%s reason=%s)",
                 id, id + 4, id + 8, id + 12,
                 CONFIG_DKS_BOARD_VARIANT, chip_major, chip_minor, key_src, id_reason_str);
    } else {
        printf("Bridge ID: %s\n", id);
    }
    fflush(stdout);

    if (id_reason == DEVICE_ID_REASON_GENERATED_FIRST_BOOT ||
        id_reason == DEVICE_ID_REASON_REGENERATED_CORRUPT ||
        id_reason == DEVICE_ID_REASON_GENERATED_NVS_ERASED) {
        ext_led_blink_new_id();
    }

    ESP_ERROR_CHECK(config_store_load());

    bridge_config_t cfg;
    config_store_get(&cfg);

    /* Initialize TCP/IP stack and default event loop once before eth_mgr / wifi_mgr */
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    syslog_sink_init();
    syslog_sink_configure(cfg.syslog_enabled, cfg.syslog_host, cfg.syslog_port, cfg.hostname);
    net_watchdog_init(cfg.net_wdt_enabled, cfg.net_wdt_timeout_s);

    esp_err_t err = eth_mgr_init(&cfg);
    if (err != ESP_OK) {
#ifdef CONFIG_DKS_ENABLE_WIRELESS
        ESP_LOGE(TAG, "Ethernet init failed (%s); continuing with Wi-Fi fallback", esp_err_to_name(err));
#else
        ESP_LOGE(TAG, "Ethernet init failed (%s); Ethernet is the only uplink on %s",
                 esp_err_to_name(err), CONFIG_DKS_BOARD_VARIANT);
#endif
    }

    /* Start UART0 console before wireless/coprocessor init so dks> never locks up */
    ESP_ERROR_CHECK(console_init());

#if defined(CONFIG_DKS_C6_AUTO_OTA) && CONFIG_DKS_C6_AUTO_OTA
    esp_err_t c6_err = c6_ota_ensure_updated();
    if (c6_err != ESP_OK) {
        ESP_LOGW(TAG, "ESP32-C6 auto-OTA check returned %s; continuing", esp_err_to_name(c6_err));
    }
#endif

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    esp_err_t wifi_err = wifi_mgr_init(&cfg);
    if (wifi_err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi init failed (%s); continuing on Ethernet", esp_err_to_name(wifi_err));
    }
    {
        esp_hosted_bt_host_stack_cfg_t bt = ESP_HOSTED_BT_HOST_STACK_CONFIG_DEFAULT();
        esp_err_t bt_err = esp_hosted_bt_host_stack_setup(&bt);
        if (bt_err != ESP_OK) {
            ESP_LOGE(TAG, "Hosted BT host stack setup failed (%s)", esp_err_to_name(bt_err));
        } else {
            esp_err_t pble_err = prov_ble_init();
            if (pble_err != ESP_OK) {
                ESP_LOGE(TAG, "prov_ble_init failed (%s)", esp_err_to_name(pble_err));
            }
        }
    }
#endif

    init_mdns(&cfg);
    radio_txn_init();
    ota_mgr_init();
    ESP_ERROR_CHECK(usb_serial_host_init(&cfg));
    clock_trust_boot();
    clock_trust_start_sntp();
    ESP_ERROR_CHECK(admin_init());
    ESP_ERROR_CHECK(sec2_mgr_init());
    ESP_ERROR_CHECK(ws_bridge_init(&cfg));
    ESP_ERROR_CHECK(prov_mgr_init());
    ESP_ERROR_CHECK(prov_http_start());

    ext_led_start();
    if (xTaskCreate(supervisor_task, "supervisor", 4096, NULL, 4, NULL) != pdPASS) {
        ESP_ERROR_CHECK(ESP_ERR_NO_MEM);
    }

    ESP_LOGI(TAG, "DKS RS-232 USB-to-WSS Bridge initialized (%s / %s)",
             BRIDGE_BOARD_NAME, CONFIG_DKS_BOARD_VARIANT);
}

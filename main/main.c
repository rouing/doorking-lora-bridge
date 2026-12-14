#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sdkconfig.h"
#include "bridge_proto.h"
#include "config_store.h"
#include "device_identity.h"
#include "dks_nvs_policy.h"
#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_efuse.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "eth_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "log_ring.h"
#include "mbedtls/platform_util.h"
#include "mdns.h"
#include "nvs_flash.h"
#include "prov_mgr.h"
#include "prov_serial.h"
#include "usb_serial_host.h"
#include "web_server.h"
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

#define SUPERVISOR_TICK_MS        100
#define WDT_FEED_TICKS            5   /* 5 * 100 ms = 500 ms */
#if CONFIG_DKS_EXT_BTN_GPIO >= 0
#define PROV_SHORT_MIN_TICKS      1   /* 1 * 100 ms = 100 ms */
#define PROV_SHORT_MAX_TICKS      20  /* 20 * 100 ms = 2000 ms */
#define SETTINGS_RESET_HOLD_TICKS 50  /* 50 * 100 ms = 5 s */
#define FULL_KEY_RESET_HOLD_TICKS 150 /* 150 * 100 ms = 15 s */
#endif

static bool s_mdns_ready = false;
#if CONFIG_DKS_EXT_LED_GPIO >= 0
static TaskHandle_t s_led_task = NULL;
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
                key_res = nvs_flash_generate_keys(keys_part, &sec_cfg);
            }
        } else if (kact == DKS_NVS_KEY_ACT_RESTART) {
            ESP_LOGE(TAG, "Unrecoverable nvs_keys error (%d); restarting", (int)kerr);
            mbedtls_platform_zeroize(&sec_cfg, sizeof(sec_cfg));
            /* shortcut: migrate to dks_restart() in Wave F3 (AD-38) */
            esp_restart();
        }

        if (key_res != ESP_OK) {
            ESP_LOGE(TAG, "nvs_keys setup failed (%s); restarting", esp_err_to_name(key_res));
            mbedtls_platform_zeroize(&sec_cfg, sizeof(sec_cfg));
            /* shortcut: migrate to dks_restart() in Wave F3 (AD-38) */
            esp_restart();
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
                /* shortcut: migrate to dks_restart() in Wave F3 (AD-38) */
                esp_restart();
            }
            continue;
        }
        ESP_LOGE(TAG, "NVS mount failed (%s, attempt=%u); restarting",
                 esp_err_to_name(err), (unsigned)attempt);
        mbedtls_platform_zeroize(&sec_cfg, sizeof(sec_cfg));
        /* shortcut: migrate to dks_restart() in Wave F3 (AD-38) */
        esp_restart();
    }
}

#if CONFIG_DKS_EXT_LED_GPIO >= 0
static void ext_led_status_task(void *arg)
{
    (void)arg;

    const gpio_config_t led_cfg = {
        .pin_bit_mask = (1ULL << CONFIG_DKS_EXT_LED_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&led_cfg) != ESP_OK) {
        vTaskDelete(NULL);
        return;
    }

    bool state = false;
    while (true) {
        if (prov_mgr_is_identifying()) {
            state = !state;
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, state ? 1 : 0);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            continue;
        }

        ws_bridge_status_t ws;
        ws_bridge_get_status(&ws);
        if (ws.connected && ws.authenticated) {
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, 1);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
        } else {
            state = !state;
            gpio_set_level(CONFIG_DKS_EXT_LED_GPIO, state ? 1 : 0);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
        }
    }
}
#endif

static void update_mdns_bridge_txt(bool prov_open, bool provisioned)
{
    if (!s_mdns_ready) {
        return;
    }

    mdns_txt_item_t txt[] = {
        { "id", device_identity_get_id() },
        { "fw", esp_app_get_description()->version },
        { "state", provisioned ? "provisioned" : "unprovisioned" },
        { "prov", prov_open ? "open" : "closed" },
    };

    esp_err_t err = mdns_service_txt_set("_dks-bridge", "_tcp", txt, sizeof(txt) / sizeof(txt[0]));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_service_txt_set(_dks-bridge._tcp) failed: %s", esp_err_to_name(err));
    }
}

static void on_prov_state_changed(bool prov_open, bool provisioned)
{
    update_mdns_bridge_txt(prov_open, provisioned);
#if CONFIG_DKS_EXT_LED_GPIO >= 0
    if (s_led_task != NULL) {
        xTaskNotifyGive(s_led_task);
    }
#endif
}

static void init_mdns(const bridge_config_t *cfg)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_init failed: %s", esp_err_to_name(err));
        return;
    }

    const char *host = (cfg && cfg->hostname[0] != '\0') ? cfg->hostname : CONFIG_DEFAULT_HOSTNAME;
    err = mdns_hostname_set(host);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_hostname_set(%s) failed: %s", host, esp_err_to_name(err));
    }

    err = mdns_instance_name_set("DoorKing LoRa USB Bridge");
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_instance_name_set failed: %s", esp_err_to_name(err));
    }

    err = mdns_service_add("DoorKing LoRa USB Bridge", "_http", "_tcp", 80, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_service_add(_http._tcp) failed: %s", esp_err_to_name(err));
    }

    bool provisioned = config_store_is_provisioned(cfg);
    mdns_txt_item_t bridge_txt[] = {
        { "id", device_identity_get_id() },
        { "fw", esp_app_get_description()->version },
        { "state", provisioned ? "provisioned" : "unprovisioned" },
        { "prov", prov_mgr_is_open() ? "open" : "closed" },
    };
    err = mdns_service_add("DoorKing LoRa USB Bridge", "_dks-bridge", "_tcp", 80,
                           bridge_txt, sizeof(bridge_txt) / sizeof(bridge_txt[0]));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_service_add(_dks-bridge._tcp) failed: %s", esp_err_to_name(err));
    } else {
        s_mdns_ready = true;
    }

    ESP_LOGI(TAG, "mDNS initialized: http://%s.local (_http._tcp + _dks-bridge._tcp)", host);
}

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

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(SUPERVISOR_TICK_MS));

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
                (void)config_store_reset();
                (void)device_identity_wipe_for_factory_key_reset();
                ws_bridge_zeroize_claim_code();
                esp_restart();
            } else if (btn_hold_ticks == SETTINGS_RESET_HOLD_TICKS) {
                ESP_LOGW(TAG, "External button held >= 5s: release before 15s for settings wipe");
            }
        } else {
            if (btn_hold_ticks >= SETTINGS_RESET_HOLD_TICKS && btn_hold_ticks < FULL_KEY_RESET_HOLD_TICKS) {
                ESP_LOGW(TAG, "Settings reset triggered via external button");
                (void)config_store_reset();
                ws_bridge_zeroize_claim_code();
                esp_restart();
            } else if (btn_hold_ticks >= PROV_SHORT_MIN_TICKS && btn_hold_ticks <= PROV_SHORT_MAX_TICKS) {
                ESP_LOGI(TAG, "External button short press detected; kicking reconnect and opening %ds provisioning window",
                         BRIDGE_PROV_BUTTON_WINDOW_S);
                ws_bridge_note_button_press();
                prov_mgr_open(BRIDGE_PROV_BUTTON_WINDOW_S);
            }
            btn_hold_ticks = 0;
        }
#endif

        /* Auto-recovery check once per second */
        if (++recovery_check_ticks >= 10) {
            recovery_check_ticks = 0;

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

            if (ws.connected || !ws_configured || !net_expected) {
                disconn_start_us = 0;
            } else {
                int64_t now_us = esp_timer_get_time();
                if (disconn_start_us == 0) {
                    disconn_start_us = now_us;
                } else if ((now_us - disconn_start_us) >= (int64_t)BRIDGE_AUTO_RECOVERY_S * 1000000LL) {
                    ESP_LOGW(TAG,
                             "WebSocket continuously disconnected for >= %ds; triggering auto-recovery reboot",
                             BRIDGE_AUTO_RECOVERY_S);
                    vTaskDelay(pdMS_TO_TICKS(200));
                    esp_restart();
                }
            }
        }
    }
}

void app_main(void)
{
    (void)log_ring_init();

    dks_nvs_init();

    /* Confirm running OTA image so bootloader does not roll back */
    (void)esp_ota_mark_app_valid_cancel_rollback();

    ESP_ERROR_CHECK(device_identity_init());

    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    unsigned chip_major = (unsigned)(chip_info.revision / 100U);
    unsigned chip_minor = (unsigned)(chip_info.revision % 100U);
    const char *fw_ver = esp_app_get_description()->version;
    const char *key_src = device_identity_get_key_source();
    const char *id = device_identity_get_id();

    printf("\nDKS RS-232 USB Bridge v%s (boardVariant=%s, chipRev=%u.%u, keySource=%s)\n",
           fw_ver, CONFIG_DKS_BOARD_VARIANT, chip_major, chip_minor, key_src);
    if (strlen(id) == DEVICE_ID_HEX_LEN) {
        printf("Bridge ID: %.4s-%.4s-%.4s-%.4s\n", id, id + 4, id + 8, id + 12);
        ESP_LOGI(TAG, "Bridge ID: %.4s-%.4s-%.4s-%.4s (variant=%s rev=%u.%u key=%s)",
                 id, id + 4, id + 8, id + 12,
                 CONFIG_DKS_BOARD_VARIANT, chip_major, chip_minor, key_src);
    } else {
        printf("Bridge ID: %s\n", id);
    }
    fflush(stdout);

    ESP_ERROR_CHECK(config_store_load());

    bridge_config_t cfg;
    config_store_get(&cfg);

    /* Initialize TCP/IP stack and default event loop once before eth_mgr / wifi_mgr */
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_err_t err = eth_mgr_init(&cfg);
    if (err != ESP_OK) {
#ifdef CONFIG_DKS_ENABLE_WIRELESS
        ESP_LOGE(TAG, "Ethernet init failed (%s); continuing with Wi-Fi fallback", esp_err_to_name(err));
#else
        ESP_LOGE(TAG, "Ethernet init failed (%s); Ethernet is the only uplink on %s",
                 esp_err_to_name(err), CONFIG_DKS_BOARD_VARIANT);
#endif
    }

#ifdef CONFIG_DKS_ENABLE_WIRELESS
    ESP_ERROR_CHECK(wifi_mgr_init(&cfg));
    {
        esp_hosted_bt_host_stack_cfg_t bt = ESP_HOSTED_BT_HOST_STACK_CONFIG_DEFAULT();
        esp_err_t bt_err = esp_hosted_bt_host_stack_setup(&bt);
        if (bt_err != ESP_OK) {
            ESP_LOGE(TAG, "Hosted BT host stack setup failed (%s)", esp_err_to_name(bt_err));
        }
    }
#endif

    init_mdns(&cfg);
    ESP_ERROR_CHECK(usb_serial_host_init(&cfg));
    ESP_ERROR_CHECK(ws_bridge_init(&cfg));
    ESP_ERROR_CHECK(prov_mgr_init(on_prov_state_changed));
    ESP_ERROR_CHECK(prov_serial_init());
    ESP_ERROR_CHECK(web_server_start());

#if CONFIG_DKS_EXT_LED_GPIO >= 0
    xTaskCreate(ext_led_status_task, "ext_led", 2048, NULL, 3, &s_led_task);
#endif
    xTaskCreate(supervisor_task, "supervisor", 3072, NULL, 4, NULL);

    ESP_LOGI(TAG, "DKS RS-232 USB-to-WSS Bridge initialized (%s / %s)",
             BRIDGE_BOARD_NAME, CONFIG_DKS_BOARD_VARIANT);
}

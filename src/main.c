#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "bridge_proto.h"
#include "config_store.h"
#include "device_identity.h"
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "eth_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "log_ring.h"
#include "mdns.h"
#include "nvs_flash.h"
#include "prov_mgr.h"
#include "prov_serial.h"
#include "usb_serial_host.h"
#include "web_server.h"
#include "wifi_mgr.h"
#include "ws_bridge.h"

static const char *TAG = "main";

/* Waveshare ESP32-S3-POE-ETH onboard WS2812B RGB LED on GPIO21 and BOOT button on GPIO0 */
#define LED_GPIO                  GPIO_NUM_21
#define LED_RMT_RES_HZ            (10 * 1000 * 1000)
#define BOOT_BTN_GPIO             GPIO_NUM_0
#define SUPERVISOR_TICK_MS        100
#define WDT_FEED_TICKS            5   /* 5 * 100 ms = 500 ms */
#define PROV_SHORT_MIN_TICKS      1   /* 1 * 100 ms = 100 ms */
#define PROV_SHORT_MAX_TICKS      20  /* 20 * 100 ms = 2000 ms */
#define SETTINGS_RESET_HOLD_TICKS 50  /* 50 * 100 ms = 5 s */
#define FULL_KEY_RESET_HOLD_TICKS 150 /* 150 * 100 ms = 15 s */

typedef enum {
    RESET_HOLD_NONE = 0,
    RESET_HOLD_SETTINGS = 1,
    RESET_HOLD_FULL_KEY = 2,
} reset_hold_mode_t;

static TaskHandle_t s_led_task = NULL;
static volatile reset_hold_mode_t s_reset_hold_mode = RESET_HOLD_NONE;
static bool s_mdns_ready = false;

static void set_rgb(led_strip_handle_t strip, uint8_t r, uint8_t g, uint8_t b)
{
    if (!strip) {
        return;
    }
    (void)led_strip_set_pixel(strip, 0, r, g, b);
    (void)led_strip_refresh(strip);
}

static void led_status_task(void *arg)
{
    (void)arg;

    led_strip_handle_t led_strip = NULL;
    const led_strip_config_t strip_config = {
        .strip_gpio_num = LED_GPIO,
        .max_leds = 1,
        .led_pixel_format = LED_PIXEL_FORMAT_GRB,
        .led_model = LED_MODEL_WS2812,
        .flags.invert_out = false,
    };
    const led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = LED_RMT_RES_HZ,
        .flags.with_dma = false,
    };

    esp_err_t err = led_strip_new_rmt_device(&strip_config, &rmt_config, &led_strip);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "led_strip_new_rmt_device failed: %s", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    (void)led_strip_clear(led_strip);

    uint64_t last_traffic_bytes = 0;
    bool blink_on = false;
    bool id_toggle = false;
    uint8_t dbl_phase = 0;
    int pulse_level = 4;
    int pulse_dir = 2;

    while (true) {
        reset_hold_mode_t hold_mode = s_reset_hold_mode;
        if (hold_mode == RESET_HOLD_FULL_KEY) {
            /* Rapid Red/White flash during 15 s full factory key reset */
            dbl_phase = 0;
            set_rgb(led_strip, 64, 0, 0);
            vTaskDelay(pdMS_TO_TICKS(70));
            set_rgb(led_strip, 64, 64, 64);
            vTaskDelay(pdMS_TO_TICKS(70));
            continue;
        }

        if (prov_mgr_is_identifying()) {
            /* 1. Identify active: rapid White/Magenta flash */
            dbl_phase = 0;
            id_toggle = !id_toggle;
            if (id_toggle) {
                set_rgb(led_strip, 80, 80, 80);
            } else {
                set_rgb(led_strip, 80, 0, 80);
            }
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(80));
            continue;
        }

        if (hold_mode == RESET_HOLD_SETTINGS) {
            /* 2. BOOT hold 5..15 s: solid Orange/Red warning */
            dbl_phase = 0;
            set_rgb(led_strip, 56, 12, 0);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            continue;
        }

        eth_status_t eth;
        wifi_status_t wifi;
        usb_host_status_t usb;
        ws_bridge_status_t ws;

        eth_mgr_get_status(&eth);
        wifi_mgr_get_status(&wifi);
        usb_serial_host_get_status(&usb);
        ws_bridge_get_status(&ws);

        bool net_up = eth.has_ip || wifi.connected;
        bool ws_authed = ws.connected && ws.authenticated;

        if (!net_up) {
            /* 3. AP fallback (no Ethernet/Wi-Fi IP): alternating Red/Amber slow blink */
            dbl_phase = 0;
            blink_on = !blink_on;
            if (blink_on) {
                set_rgb(led_strip, 32, 0, 0);
            } else {
                set_rgb(led_strip, 28, 14, 0);
            }
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(550));
        } else if (!ws_authed && prov_mgr_is_open()) {
            /* 4. Provisioning window open (not authenticated): Violet/Purple pulse */
            dbl_phase = 0;
            set_rgb(led_strip, (uint8_t)pulse_level, 0, (uint8_t)(pulse_level + 6));
            pulse_level += pulse_dir;
            if (pulse_level >= 32) {
                pulse_level = 32;
                pulse_dir = -2;
            } else if (pulse_level <= 4) {
                pulse_level = 4;
                pulse_dir = 2;
            }
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(45));
        } else if (!ws_authed) {
            /* 5. Not connected (network IP up, wss:// not authenticated): slow Red pulse */
            dbl_phase = 0;
            set_rgb(led_strip, (uint8_t)pulse_level, 0, 0);
            pulse_level += pulse_dir;
            if (pulse_level >= 32) {
                pulse_level = 32;
                pulse_dir = -2;
            } else if (pulse_level <= 2) {
                pulse_level = 2;
                pulse_dir = 2;
            }
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(55));
        } else if (ws.server_state == BRIDGE_SERVER_STATE_PENDING) {
            /* 6. Connected, state == pending: slow Amber/Yellow pulse */
            dbl_phase = 0;
            set_rgb(led_strip, (uint8_t)pulse_level, (uint8_t)(pulse_level * 2 / 3), 0);
            pulse_level += pulse_dir;
            if (pulse_level >= 30) {
                pulse_level = 30;
                pulse_dir = -2;
            } else if (pulse_level <= 4) {
                pulse_level = 4;
                pulse_dir = 2;
            }
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(60));
        } else if (ws.server_state == BRIDGE_SERVER_STATE_ASSIGNED && !usb.connected) {
            /* 8. Connected, state == assigned, USB serial NOT ready: Orange double-blink */
            switch (dbl_phase) {
            case 0:
                set_rgb(led_strip, 44, 14, 0);
                dbl_phase = 1;
                (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(120));
                break;
            case 1:
                set_rgb(led_strip, 0, 0, 0);
                dbl_phase = 2;
                (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(120));
                break;
            case 2:
                set_rgb(led_strip, 44, 14, 0);
                dbl_phase = 3;
                (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(120));
                break;
            default:
                set_rgb(led_strip, 0, 0, 0);
                dbl_phase = 0;
                (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(750));
                break;
            }
        } else if (ws.server_state == BRIDGE_SERVER_STATE_ASSIGNED && usb.connected) {
            /* 9. Connected, state == assigned, USB serial ready: solid Green (brief Cyan flash on traffic) */
            dbl_phase = 0;
            uint64_t total_traffic = ws.rx_bytes + ws.tx_bytes + usb.rx_bytes + usb.tx_bytes;
            bool active_traffic = (total_traffic != last_traffic_bytes);
            if (active_traffic) {
                last_traffic_bytes = total_traffic;
            }
            if (active_traffic || ws.session_open) {
                set_rgb(led_strip, 0, 22, 26);
                (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(60));
                if (s_reset_hold_mode == RESET_HOLD_NONE && !prov_mgr_is_identifying()) {
                    set_rgb(led_strip, 0, 24, 0);
                    (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(140));
                }
            } else {
                set_rgb(led_strip, 0, 24, 0);
                (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));
            }
        } else {
            /* 7. Connected, state == unassigned (or unknown): slow Blue pulse */
            dbl_phase = 0;
            set_rgb(led_strip, 0, 0, (uint8_t)pulse_level);
            pulse_level += pulse_dir;
            if (pulse_level >= 28) {
                pulse_level = 28;
                pulse_dir = -2;
            } else if (pulse_level <= 2) {
                pulse_level = 2;
                pulse_dir = 2;
            }
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(55));
        }
    }
}

static void update_mdns_bridge_txt(bool prov_open, bool provisioned)
{
    if (!s_mdns_ready) {
        return;
    }

    mdns_txt_item_t txt[] = {
        { "id", device_identity_get_id() },
        { "fw", BRIDGE_FIRMWARE_VERSION },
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
    if (s_led_task != NULL) {
        xTaskNotifyGive(s_led_task);
    }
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
        { "fw", BRIDGE_FIRMWARE_VERSION },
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

    const gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << BOOT_BTN_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t gpio_err = gpio_config(&btn_cfg);
    if (gpio_err != ESP_OK) {
        ESP_LOGW(TAG, "BOOT button GPIO0 config failed: %s", esp_err_to_name(gpio_err));
    }

    esp_err_t wdt_err = esp_task_wdt_add(NULL);
    if (wdt_err != ESP_OK) {
        ESP_LOGW(TAG, "esp_task_wdt_add failed: %s", esp_err_to_name(wdt_err));
    }

    uint32_t wdt_ticks = 0;
    uint32_t btn_hold_ticks = 0;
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

        /* BOOT button (GPIO0):
         * - Short press (100 ms..2000 ms, on release): send button short event + open 120 s prov window
         * - Hold 5..15 s (on release): wipe settings only (bridge_cfg), preserve ECDSA identity keypair
         * - Hold >= 15 s (immediate): wipe settings AND ECDSA identity keypair, reboot */
        if (gpio_get_level(BOOT_BTN_GPIO) == 0) {
            btn_hold_ticks++;
            if (btn_hold_ticks >= FULL_KEY_RESET_HOLD_TICKS) {
                s_reset_hold_mode = RESET_HOLD_FULL_KEY;
                if (s_led_task != NULL) {
                    xTaskNotifyGive(s_led_task);
                }
                ESP_LOGW(TAG, "Full factory reset (new key) triggered via BOOT button");
                for (int i = 0; i < 10; i++) {
                    if (wdt_err == ESP_OK) {
                        (void)esp_task_wdt_reset();
                    }
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
                (void)config_store_reset();
                (void)device_identity_wipe_for_factory_key_reset();
                esp_restart();
            } else if (btn_hold_ticks == SETTINGS_RESET_HOLD_TICKS) {
                s_reset_hold_mode = RESET_HOLD_SETTINGS;
                if (s_led_task != NULL) {
                    xTaskNotifyGive(s_led_task);
                }
                ESP_LOGW(TAG, "BOOT held >= 5s: release before 15s for settings wipe, or keep holding for full key reset");
            }
        } else {
            if (btn_hold_ticks >= SETTINGS_RESET_HOLD_TICKS && btn_hold_ticks < FULL_KEY_RESET_HOLD_TICKS) {
                ESP_LOGW(TAG, "Settings reset triggered via BOOT button (preserving ECDSA identity)");
                (void)config_store_reset();
                esp_restart();
            } else if (btn_hold_ticks >= PROV_SHORT_MIN_TICKS && btn_hold_ticks <= PROV_SHORT_MAX_TICKS) {
                ESP_LOGI(TAG, "BOOT short press detected; sending button event and opening %ds provisioning window",
                         BRIDGE_PROV_BUTTON_WINDOW_S);
                (void)ws_bridge_send_button_short();
                prov_mgr_open(BRIDGE_PROV_BUTTON_WINDOW_S);
                if (s_led_task != NULL) {
                    xTaskNotifyGive(s_led_task);
                }
            }
            if (s_reset_hold_mode != RESET_HOLD_NONE) {
                s_reset_hold_mode = RESET_HOLD_NONE;
                if (s_led_task != NULL) {
                    xTaskNotifyGive(s_led_task);
                }
            }
            btn_hold_ticks = 0;
        }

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
            bool net_expected = eth.link_up || (cfg.wifi_ssid[0] != '\0');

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

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing NVS partition (%s)", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* Confirm running OTA image so bootloader does not roll back */
    (void)esp_ota_mark_app_valid_cancel_rollback();

    ESP_ERROR_CHECK(device_identity_init());
    {
        const char *id = device_identity_get_id();
        if (strlen(id) == DEVICE_ID_HEX_LEN) {
            printf("Bridge ID: %.4s-%.4s-%.4s-%.4s\n", id, id + 4, id + 8, id + 12);
            fflush(stdout);
            ESP_LOGI(TAG, "Bridge ID: %.4s-%.4s-%.4s-%.4s", id, id + 4, id + 8, id + 12);
        } else {
            printf("Bridge ID: %s\n", id);
            fflush(stdout);
        }
    }
    ESP_ERROR_CHECK(config_store_load());

    bridge_config_t cfg;
    config_store_get(&cfg);

    /* Initialize TCP/IP stack and default event loop once before eth_mgr and wifi_mgr */
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    err = eth_mgr_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Ethernet init failed (%s); continuing with Wi-Fi fallback", esp_err_to_name(err));
    }

    ESP_ERROR_CHECK(wifi_mgr_init(&cfg));
    init_mdns(&cfg);
    ESP_ERROR_CHECK(usb_serial_host_init(&cfg));
    ESP_ERROR_CHECK(ws_bridge_init(&cfg));
    ESP_ERROR_CHECK(prov_mgr_init(on_prov_state_changed));
    ESP_ERROR_CHECK(prov_serial_init());
    ESP_ERROR_CHECK(web_server_start());

    xTaskCreate(led_status_task, "led_status", 3072, NULL, 3, &s_led_task);
    xTaskCreate(supervisor_task, "supervisor", 3072, NULL, 4, NULL);

    ESP_LOGI(TAG, "DKS RS-232 USB-to-WSS Bridge initialized (Waveshare ESP32-S3-POE-ETH)");
}

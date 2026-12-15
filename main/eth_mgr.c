#include "eth_mgr.h"

#include <stdio.h>
#include <string.h>
#include "esp_eth.h"
#include "esp_eth_mac_esp.h"
#include "esp_eth_netif_glue.h"
#include "esp_eth_phy_ip101.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "eth_mgr";

/* Waveshare ESP32-P4-POE-ETH / ESP32-P4-NANO-WIFI6-DB internal EMAC + IP101GRI RMII */
#define ETH_RMII_CRS_DV_GPIO   28
#define ETH_RMII_RXD0_GPIO     29
#define ETH_RMII_RXD1_GPIO     30
#define ETH_RMII_MDC_GPIO      31
#define ETH_RMII_TXD0_GPIO     34
#define ETH_RMII_TXD1_GPIO     35
#define ETH_RMII_TX_EN_GPIO    49
#define ETH_RMII_REF_CLK_GPIO  50
#define ETH_PHY_RST_GPIO       51
#define ETH_RMII_MDIO_GPIO     52
#define ETH_PHY_ADDR           1

static SemaphoreHandle_t s_status_mutex = NULL;
static esp_eth_handle_t s_eth_handle = NULL;
static esp_netif_t *s_eth_netif = NULL;
static eth_status_t s_status;

static uint8_t s_phy_mode = 0;

static esp_err_t apply_phy_mode_stopped(esp_eth_handle_t h, uint8_t mode)
{
    bool autoneg = (mode == 0U);
    esp_err_t err = esp_eth_ioctl(h, ETH_CMD_S_AUTONEGO, &autoneg);
    if (err != ESP_OK || autoneg) {
        return err;
    }
    eth_speed_t speed = (mode == 1U || mode == 2U) ? ETH_SPEED_100M : ETH_SPEED_10M;
    eth_duplex_t duplex = (mode == 1U || mode == 3U) ? ETH_DUPLEX_FULL : ETH_DUPLEX_HALF;
    err = esp_eth_ioctl(h, ETH_CMD_S_SPEED, &speed);
    if (err != ESP_OK) {
        return err;
    }
    return esp_eth_ioctl(h, ETH_CMD_S_DUPLEX_MODE, &duplex);
}

esp_err_t eth_mgr_set_phy_mode(uint8_t mode)
{
    if (mode > 4U) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_eth_handle) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Link configuration is only allowed while the driver is stopped. */
    (void)esp_eth_stop(s_eth_handle);
    esp_err_t err = apply_phy_mode_stopped(s_eth_handle, mode);
    esp_err_t start_err = esp_eth_start(s_eth_handle);
    if (err == ESP_OK) {
        s_phy_mode = mode;
        err = start_err;
    }
    return err;
}

uint8_t eth_mgr_get_phy_mode(void)
{
    return s_phy_mode;
}

static void eth_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_base;

    esp_eth_handle_t eth_handle = *(esp_eth_handle_t *)event_data;

    switch (event_id) {
    case ETHERNET_EVENT_CONNECTED: {
        eth_speed_t speed = ETH_SPEED_10M;
        eth_duplex_t duplex = ETH_DUPLEX_HALF;
        (void)esp_eth_ioctl(eth_handle, ETH_CMD_G_SPEED, &speed);
        (void)esp_eth_ioctl(eth_handle, ETH_CMD_G_DUPLEX_MODE, &duplex);

        uint16_t speed_mbps = (speed == ETH_SPEED_100M) ? 100 : 10;
        bool full_duplex = (duplex == ETH_DUPLEX_FULL);

        xSemaphoreTake(s_status_mutex, portMAX_DELAY);
        s_status.link_up = true;
        s_status.speed_mbps = speed_mbps;
        s_status.full_duplex = full_duplex;
        xSemaphoreGive(s_status_mutex);

        ESP_LOGI(TAG, "Ethernet link UP (%u Mbps %s duplex)",
                 speed_mbps, full_duplex ? "full" : "half");
        if (s_eth_netif != NULL) {
            esp_err_t ll_err = esp_netif_create_ip6_linklocal(s_eth_netif);
            if (ll_err != ESP_OK) {
                ESP_LOGW(TAG, "create_ip6_linklocal failed: %s", esp_err_to_name(ll_err));
            }
        }
        break;
    }

    case ETHERNET_EVENT_DISCONNECTED:
        xSemaphoreTake(s_status_mutex, portMAX_DELAY);
        s_status.link_up = false;
        s_status.has_ip = false;
        s_status.ip_str[0] = '\0';
        s_status.speed_mbps = 0;
        s_status.full_duplex = false;
        xSemaphoreGive(s_status_mutex);
        ESP_LOGW(TAG, "Ethernet link DOWN");
        break;

    case ETHERNET_EVENT_START:
        ESP_LOGI(TAG, "Ethernet started");
        break;

    case ETHERNET_EVENT_STOP:
        xSemaphoreTake(s_status_mutex, portMAX_DELAY);
        s_status.link_up = false;
        s_status.has_ip = false;
        s_status.ip_str[0] = '\0';
        s_status.speed_mbps = 0;
        s_status.full_duplex = false;
        xSemaphoreGive(s_status_mutex);
        ESP_LOGI(TAG, "Ethernet stopped");
        break;

    default:
        break;
    }
}

static void apply_dns_to_netif(esp_netif_t *netif, const bridge_config_t *cfg)
{
    if (!netif || !cfg) {
        return;
    }
    const char *primary = (cfg->dns_primary[0] != '\0') ? cfg->dns_primary
                                                        : (cfg->eth_use_static ? cfg->eth_dns : "");
    if (primary[0] != '\0') {
        esp_netif_dns_info_t dns_info = {0};
        if (esp_netif_str_to_ip4(primary, &dns_info.ip.u_addr.ip4) == ESP_OK) {
            dns_info.ip.type = ESP_IPADDR_TYPE_V4;
            esp_err_t err = esp_netif_set_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns_info);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "esp_netif_set_dns_info(MAIN) failed: %s", esp_err_to_name(err));
            }
        }
    }
    if (cfg->dns_primary[0] != '\0' && cfg->dns_backup[0] != '\0') {
        esp_netif_dns_info_t dns2 = {0};
        if (esp_netif_str_to_ip4(cfg->dns_backup, &dns2.ip.u_addr.ip4) == ESP_OK) {
            dns2.ip.type = ESP_IPADDR_TYPE_V4;
            esp_err_t err = esp_netif_set_dns_info(netif, ESP_NETIF_DNS_BACKUP, &dns2);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "esp_netif_set_dns_info(BACKUP) failed: %s", esp_err_to_name(err));
            }
        }
    }
}

static void ip_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_base;

    if (event_id == IP_EVENT_ETH_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        char ip_buf[16] = {0};
        char mask_buf[16] = {0};
        char gw_buf[16] = {0};
        esp_ip4addr_ntoa(&event->ip_info.ip, ip_buf, sizeof(ip_buf));
        esp_ip4addr_ntoa(&event->ip_info.netmask, mask_buf, sizeof(mask_buf));
        esp_ip4addr_ntoa(&event->ip_info.gw, gw_buf, sizeof(gw_buf));

        xSemaphoreTake(s_status_mutex, portMAX_DELAY);
        s_status.has_ip = true;
        strncpy(s_status.ip_str, ip_buf, sizeof(s_status.ip_str) - 1);
        s_status.ip_str[sizeof(s_status.ip_str) - 1] = '\0';
        xSemaphoreGive(s_status_mutex);

        bridge_config_t cfg;
        config_store_get(&cfg);
        if (cfg.dns_primary[0] != '\0') {
            apply_dns_to_netif(s_eth_netif, &cfg);
        }

        ESP_LOGI(TAG, "Ethernet got IP: %s (mask %s, gw %s)", ip_buf, mask_buf, gw_buf);
    } else if (event_id == IP_EVENT_ETH_LOST_IP) {
        xSemaphoreTake(s_status_mutex, portMAX_DELAY);
        s_status.has_ip = false;
        s_status.ip_str[0] = '\0';
        xSemaphoreGive(s_status_mutex);
        ESP_LOGW(TAG, "Ethernet lost IP");
    }
}

static esp_err_t apply_static_ip(esp_netif_t *netif, const bridge_config_t *cfg)
{
    esp_err_t err = esp_netif_dhcpc_stop(netif);
    if (err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
        ESP_LOGE(TAG, "esp_netif_dhcpc_stop failed: %s", esp_err_to_name(err));
        return err;
    }

    esp_netif_ip_info_t ip_info = {0};
    if (esp_netif_str_to_ip4(cfg->eth_ip, &ip_info.ip) != ESP_OK ||
        esp_netif_str_to_ip4(cfg->eth_netmask, &ip_info.netmask) != ESP_OK) {
        ESP_LOGE(TAG, "Invalid static IP/netmask (%s / %s)", cfg->eth_ip, cfg->eth_netmask);
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->eth_gateway[0] != '\0') {
        if (esp_netif_str_to_ip4(cfg->eth_gateway, &ip_info.gw) != ESP_OK) {
            ESP_LOGE(TAG, "Invalid static gateway (%s)", cfg->eth_gateway);
            return ESP_ERR_INVALID_ARG;
        }
    }

    err = esp_netif_set_ip_info(netif, &ip_info);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_set_ip_info failed: %s", esp_err_to_name(err));
        return err;
    }

    apply_dns_to_netif(netif, cfg);

    ESP_LOGI(TAG, "Configured Ethernet static IP: %s / %s gw=%s dns=%s",
             cfg->eth_ip, cfg->eth_netmask,
             cfg->eth_gateway[0] ? cfg->eth_gateway : "none",
             cfg->eth_dns[0] ? cfg->eth_dns : "none");
    return ESP_OK;
}

esp_err_t eth_mgr_init(const bridge_config_t *cfg)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!s_status_mutex) {
        s_status_mutex = xSemaphoreCreateMutex();
        if (!s_status_mutex) {
            return ESP_ERR_NO_MEM;
        }
    }
    memset(&s_status, 0, sizeof(s_status));

    eth_esp32_emac_config_t esp32_emac_config = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    esp32_emac_config.smi_gpio.mdc_num = ETH_RMII_MDC_GPIO;
    esp32_emac_config.smi_gpio.mdio_num = ETH_RMII_MDIO_GPIO;
    esp32_emac_config.interface = EMAC_DATA_INTERFACE_RMII;
    esp32_emac_config.clock_config.rmii.clock_mode = EMAC_CLK_EXT_IN;
    esp32_emac_config.clock_config.rmii.clock_gpio = ETH_RMII_REF_CLK_GPIO;
    esp32_emac_config.emac_dataif_gpio.rmii.crs_dv_num = ETH_RMII_CRS_DV_GPIO;
    esp32_emac_config.emac_dataif_gpio.rmii.rxd0_num = ETH_RMII_RXD0_GPIO;
    esp32_emac_config.emac_dataif_gpio.rmii.rxd1_num = ETH_RMII_RXD1_GPIO;
    esp32_emac_config.emac_dataif_gpio.rmii.txd0_num = ETH_RMII_TXD0_GPIO;
    esp32_emac_config.emac_dataif_gpio.rmii.txd1_num = ETH_RMII_TXD1_GPIO;
    esp32_emac_config.emac_dataif_gpio.rmii.tx_en_num = ETH_RMII_TX_EN_GPIO;

    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    phy_config.phy_addr = ETH_PHY_ADDR;
    phy_config.reset_gpio_num = ETH_PHY_RST_GPIO;

    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&esp32_emac_config, &mac_config);
    if (!mac) {
        ESP_LOGE(TAG, "esp_eth_mac_new_esp32 failed");
        return ESP_FAIL;
    }

    esp_eth_phy_t *phy = esp_eth_phy_new_ip101(&phy_config);
    if (!phy) {
        ESP_LOGE(TAG, "esp_eth_phy_new_ip101 failed");
        return ESP_FAIL;
    }

    esp_eth_config_t eth_config = ETH_DEFAULT_CONFIG(mac, phy);
    esp_err_t err = esp_eth_driver_install(&eth_config, &s_eth_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_eth_driver_install failed: %s", esp_err_to_name(err));
        return err;
    }

    uint8_t eth_mac[6] = {0};
    err = esp_eth_ioctl(s_eth_handle, ETH_CMD_G_MAC_ADDR, eth_mac);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ETH_CMD_G_MAC_ADDR failed: %s", esp_err_to_name(err));
        return err;
    }

    snprintf(s_status.mac_str, sizeof(s_status.mac_str),
             "%02X:%02X:%02X:%02X:%02X:%02X",
             eth_mac[0], eth_mac[1], eth_mac[2],
             eth_mac[3], eth_mac[4], eth_mac[5]);

    esp_netif_config_t eth_netif_cfg = ESP_NETIF_DEFAULT_ETH();
    s_eth_netif = esp_netif_new(&eth_netif_cfg);
    if (!s_eth_netif) {
        ESP_LOGE(TAG, "esp_netif_new(ETH) failed");
        return ESP_FAIL;
    }

    if (cfg->hostname[0] != '\0') {
        (void)esp_netif_set_hostname(s_eth_netif, cfg->hostname);
    }

    err = esp_netif_attach(s_eth_netif, esp_eth_new_netif_glue(s_eth_handle));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_attach failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &eth_event_handler, NULL);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &ip_event_handler, NULL);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_LOST_IP, &ip_event_handler, NULL);
    if (err != ESP_OK) {
        return err;
    }

    if (cfg->eth_use_static) {
        err = apply_static_ip(s_eth_netif, cfg);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Falling back to DHCP due to static IP error");
            (void)esp_netif_dhcpc_start(s_eth_netif);
        }
    }

    if (cfg->eth_phy_mode != 0U) {
        err = apply_phy_mode_stopped(s_eth_handle, cfg->eth_phy_mode);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "PHY mode %u apply failed (%s); using auto-negotiation",
                     (unsigned)cfg->eth_phy_mode, esp_err_to_name(err));
            bool autoneg = true;
            (void)esp_eth_ioctl(s_eth_handle, ETH_CMD_S_AUTONEGO, &autoneg);
        } else {
            s_phy_mode = cfg->eth_phy_mode;
        }
    }

    err = esp_eth_start(s_eth_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_eth_start failed: %s", esp_err_to_name(err));
        return err;
    }

    xSemaphoreTake(s_status_mutex, portMAX_DELAY);
    s_status.initialized = true;
    xSemaphoreGive(s_status_mutex);

    ESP_LOGI(TAG, "W5500 Ethernet initialized (MAC %s, %s)",
             s_status.mac_str, cfg->eth_use_static ? "Static IP" : "DHCP");
    return ESP_OK;
}

void eth_mgr_get_status(eth_status_t *out)
{
    if (!out) {
        return;
    }
    if (!s_status_mutex) {
        memset(out, 0, sizeof(*out));
        return;
    }

    xSemaphoreTake(s_status_mutex, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_status_mutex);
}

void eth_mgr_apply_dns(const bridge_config_t *cfg)
{
    apply_dns_to_netif(s_eth_netif, cfg);
}

esp_netif_t *eth_mgr_get_netif(void)
{
    return s_eth_netif;
}

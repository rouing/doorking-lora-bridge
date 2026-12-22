#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_FIXED_BAUD_RATE  19200U
#define DKS_FIXED_DATA_BITS  8U
#define DKS_FIXED_PARITY     0U
#define DKS_FIXED_STOP_BITS  0U

typedef struct {
    const char *hostname;
    bool eth_use_static;
    const char *eth_ip;
    const char *eth_netmask;
    const char *eth_gateway;
    const char *eth_dns;
    const char *server_host;
    uint32_t baud_rate;
    uint8_t data_bits;
    uint8_t parity;
    uint8_t stop_bits;
} dks_cfg_fields_t;

/* Strict dotted-quad IPv4 parser: four decimal octets 0..255, no leading zeros. */
bool dks_ipv4_parse(const char *str, uint8_t out[4]);

/* Validate hostname: 1..32 chars, lowercase [a-z0-9-], no leading or trailing '-'. */
bool dks_hostname_valid(const char *hostname);

/* Validate bridge configuration fields (UD-F4 fixed 19200 8N1, UD-F12 any valid wss:// URL). */
bool dks_cfg_validate(const dks_cfg_fields_t *cfg);

#ifdef __cplusplus
}
#endif

#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Line-oriented output callback for network diagnostic commands.
 *
 * @param line NUL-terminated formatted output line (without trailing newline).
 * @param ctx  Opaque caller context passed to the diagnostic function.
 */
typedef void (*net_diag_print_fn)(const char *line, void *ctx);

/**
 * @brief Ping a hostname or IP address (IPv4/IPv6) via ICMP echo.
 *
 * Resolves @p host with getaddrinfo(), sends @p count (clamped to 1..20,
 * 0 defaults to 4) ICMP echoes at 1000 ms interval and 1000 ms timeout,
 * prints each reply or timeout, and prints a summary line. Resets the
 * Task Watchdog Timer in <= 2 s slices while waiting.
 *
 * @param host     Hostname or IP literal to ping.
 * @param count    Number of echo requests (0 -> 4, >20 -> 20).
 * @param print_cb Optional line output callback (falls back to printf if NULL).
 * @param ctx      Opaque context passed to @p print_cb.
 * @return ESP_OK on completion, ESP_ERR_INVALID_ARG on bad input,
 *         ESP_ERR_TIMEOUT if session wait timed out, or error from DNS/ping.
 */
esp_err_t net_diag_ping(const char *host, uint32_t count, net_diag_print_fn print_cb, void *ctx);

/**
 * @brief Resolve a hostname with getaddrinfo() and print all IPv4/IPv6 results.
 *
 * @param host     Hostname or IP literal to look up.
 * @param print_cb Optional line output callback (falls back to printf if NULL).
 * @param ctx      Opaque context passed to @p print_cb.
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG on bad input, ESP_FAIL on DNS error.
 */
esp_err_t net_diag_lookup(const char *host, net_diag_print_fn print_cb, void *ctx);

/**
 * @brief Print active network interface details (MAC, IPv4, DNS, IPv6, PHY, Wi-Fi).
 *
 * @param print_cb Optional line output callback (falls back to printf if NULL).
 * @param ctx      Opaque context passed to @p print_cb.
 * @return ESP_OK on completion.
 */
esp_err_t net_diag_print_info(net_diag_print_fn print_cb, void *ctx);

#ifdef __cplusplus
}
#endif

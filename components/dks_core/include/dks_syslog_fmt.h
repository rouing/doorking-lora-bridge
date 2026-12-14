#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_SYSLOG_FACILITY_LOCAL0 16U

#define DKS_SYSLOG_SEV_EMERG   0U
#define DKS_SYSLOG_SEV_ALERT   1U
#define DKS_SYSLOG_SEV_CRIT    2U
#define DKS_SYSLOG_SEV_ERR     3U
#define DKS_SYSLOG_SEV_WARNING 4U
#define DKS_SYSLOG_SEV_NOTICE  5U
#define DKS_SYSLOG_SEV_INFO    6U
#define DKS_SYSLOG_SEV_DEBUG   7U

#define DKS_SYSLOG_MAX_LINE    512U
#define DKS_SYSLOG_EPOCH_FLOOR 1700000000LL

/*
 * Map an ESP-IDF log level character ('E', 'W', 'I', 'D', 'V') to RFC 5424
 * syslog severity. Unrecognized characters default to DKS_SYSLOG_SEV_INFO (6).
 */
uint8_t dks_syslog_severity_from_esp_char(char level_ch);

/*
 * Extract RFC 5424 syslog severity from an ESP-IDF formatted log line
 * (handling optional leading ANSI CSI color escape sequences).
 * Defaults to DKS_SYSLOG_SEV_INFO (6) if no level prefix is recognized.
 */
uint8_t dks_syslog_severity_from_esp_line(const char *line);

/*
 * Format an RFC 5424 syslog message into `out` (capacity `out_cap`):
 *   <PRI>1 YYYY-MM-DDTHH:MM:SSZ <host> <app> - - - <msg>
 *
 * - Uses "-" for TIMESTAMP when `epoch_s < DKS_SYSLOG_EPOCH_FLOOR`.
 * - Uses "-" for HOSTNAME or APP-NAME when NULL or empty.
 * - Sanitizes control characters, CR, and LF from `msg` (trailing CR/LF trimmed).
 * - Caps total output buffer usage at min(out_cap, DKS_SYSLOG_MAX_LINE) bytes,
 *   always NUL-terminated when `out != NULL && out_cap > 0`.
 * - Returns number of bytes written excluding the NUL terminator.
 */
size_t dks_syslog_format(
    char *out,
    size_t out_cap,
    uint8_t facility,
    uint8_t severity,
    int64_t epoch_s,
    const char *hostname,
    const char *app_name,
    const char *msg);

#ifdef __cplusplus
}
#endif

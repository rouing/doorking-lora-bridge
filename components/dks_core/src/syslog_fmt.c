#include "dks_syslog_fmt.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static void sanitize_header_token(const char *src, char *dst, size_t dst_cap)
{
    if (dst_cap == 0U) {
        return;
    }
    if (!src || src[0] == '\0') {
        if (dst_cap >= 2U) {
            dst[0] = '-';
            dst[1] = '\0';
        } else {
            dst[0] = '\0';
        }
        return;
    }

    size_t pos = 0U;
    for (size_t i = 0U; src[i] != '\0' && pos + 1U < dst_cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c <= 0x20U || c >= 0x7fU) {
            dst[pos++] = '_';
        } else {
            dst[pos++] = (char)c;
        }
    }
    if (pos == 0U) {
        if (dst_cap >= 2U) {
            dst[0] = '-';
            dst[1] = '\0';
        } else {
            dst[0] = '\0';
        }
        return;
    }
    dst[pos] = '\0';
}

/* Howard Hinnant's civil-from-days algorithm: converts days since 1970-01-01 to UTC Y/M/D. */
static void format_utc_timestamp(int64_t epoch_s, char *out, size_t out_cap)
{
    if (epoch_s < DKS_SYSLOG_EPOCH_FLOOR) {
        (void)snprintf(out, out_cap, "-");
        return;
    }

    int64_t days = epoch_s / 86400LL;
    int64_t rem = epoch_s % 86400LL;
    if (rem < 0) {
        rem += 86400LL;
        days -= 1LL;
    }

    int hh = (int)(rem / 3600LL);
    int mm = (int)((rem % 3600LL) / 60LL);
    int ss = (int)(rem % 60LL);

    int64_t z = days + 719468LL;
    int64_t era = (z >= 0 ? z : z - 146096LL) / 146097LL;
    int64_t doe = z - era * 146097LL;
    int64_t yoe = (doe - doe / 1460LL + doe / 36524LL - doe / 146096LL) / 365LL;
    int64_t y = yoe + era * 400LL;
    int64_t doy = doe - (365LL * yoe + yoe / 4LL - yoe / 100LL);
    int64_t mp = (5LL * doy + 2LL) / 153LL;
    int d = (int)(doy - (153LL * mp + 2LL) / 5LL + 1LL);
    int m = (int)(mp + (mp < 10LL ? 3LL : -9LL));
    y += (m <= 2) ? 1LL : 0LL;

    (void)snprintf(out, out_cap, "%04lld-%02d-%02dT%02d:%02d:%02dZ",
                   (long long)y, m, d, hh, mm, ss);
}

static bool has_non_newline_after(const char *s, size_t idx)
{
    for (size_t i = idx; s[i] != '\0'; i++) {
        if (s[i] != '\r' && s[i] != '\n') {
            return true;
        }
    }
    return false;
}

uint8_t dks_syslog_severity_from_esp_char(char level_ch)
{
    switch (level_ch) {
    case 'E':
    case 'e':
        return DKS_SYSLOG_SEV_ERR;
    case 'W':
    case 'w':
        return DKS_SYSLOG_SEV_WARNING;
    case 'I':
    case 'i':
        return DKS_SYSLOG_SEV_INFO;
    case 'D':
    case 'd':
    case 'V':
    case 'v':
        return DKS_SYSLOG_SEV_DEBUG;
    default:
        return DKS_SYSLOG_SEV_INFO;
    }
}

uint8_t dks_syslog_severity_from_esp_line(const char *line)
{
    if (!line) {
        return DKS_SYSLOG_SEV_INFO;
    }

    size_t i = 0U;
    while (line[i] == ' ' || line[i] == '\t') {
        i++;
    }
    if (line[i] == '\x1b' && line[i + 1U] == '[') {
        i += 2U;
        size_t limit = i + 16U;
        while (i < limit && line[i] != '\0' && line[i] != 'm') {
            i++;
        }
        if (line[i] == 'm') {
            i++;
        }
    }

    char ch = line[i];
    if ((ch == 'E' || ch == 'W' || ch == 'I' || ch == 'D' || ch == 'V') &&
        (line[i + 1U] == ' ' || line[i + 1U] == '(')) {
        return dks_syslog_severity_from_esp_char(ch);
    }

    return DKS_SYSLOG_SEV_INFO;
}

size_t dks_syslog_format(
    char *out,
    size_t out_cap,
    uint8_t facility,
    uint8_t severity,
    int64_t epoch_s,
    const char *hostname,
    const char *app_name,
    const char *msg)
{
    if (!out || out_cap == 0U) {
        return 0U;
    }
    if (out_cap == 1U) {
        out[0] = '\0';
        return 0U;
    }

    size_t cap = (out_cap > DKS_SYSLOG_MAX_LINE) ? DKS_SYSLOG_MAX_LINE : out_cap;
    uint8_t fac = (facility <= 23U) ? facility : DKS_SYSLOG_FACILITY_LOCAL0;
    uint8_t sev = (uint8_t)(severity & 0x07U);
    unsigned int pri = (unsigned int)fac * 8U + (unsigned int)sev;

    char ts_buf[32];
    format_utc_timestamp(epoch_s, ts_buf, sizeof(ts_buf));

    char host_buf[256];
    sanitize_header_token(hostname, host_buf, sizeof(host_buf));

    char app_buf[49];
    sanitize_header_token(app_name, app_buf, sizeof(app_buf));

    int hdr_len = snprintf(out, cap, "<%u>1 %s %s %s - - - ",
                           pri, ts_buf, host_buf, app_buf);
    if (hdr_len < 0) {
        out[0] = '\0';
        return 0U;
    }
    if ((size_t)hdr_len >= cap) {
        out[cap - 1U] = '\0';
        return cap - 1U;
    }

    size_t pos = (size_t)hdr_len;
    if (msg != NULL) {
        for (size_t i = 0U; msg[i] != '\0' && pos + 1U < cap; i++) {
            unsigned char c = (unsigned char)msg[i];
            if (c == '\r') {
                if (has_non_newline_after(msg, i + 1U) && msg[i + 1U] != '\n') {
                    out[pos++] = ' ';
                }
            } else if (c == '\n') {
                if (has_non_newline_after(msg, i + 1U)) {
                    out[pos++] = ' ';
                }
            } else if (c < 0x20U || c == 0x7fU) {
                out[pos++] = ' ';
            } else {
                out[pos++] = (char)c;
            }
        }
    }

    out[pos] = '\0';
    return pos;
}

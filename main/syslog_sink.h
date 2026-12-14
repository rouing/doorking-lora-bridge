#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SYSLOG_SINK_HOST_MAX 128U

typedef struct {
    bool enabled;
    char host[SYSLOG_SINK_HOST_MAX];
    uint16_t port;
    uint32_t sent;
    uint32_t dropped;
    uint32_t errors;
} syslog_sink_status_t;

void syslog_sink_init(void);
void syslog_sink_configure(bool enabled, const char *host, uint16_t port, const char *hostname);
void syslog_sink_enqueue(uint8_t severity, const char *line);
void syslog_sink_get_status(syslog_sink_status_t *out);

#ifdef __cplusplus
}
#endif

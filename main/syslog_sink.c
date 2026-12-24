#include "syslog_sink.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "dks_syslog_fmt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

/*
 * IMPORTANT: Never call ESP_LOG* anywhere in this file.
 * log_ring_vprintf() calls syslog_sink_enqueue(), so logging here would
 * cause unbounded recursion or deadlock.
 */

#define SYSLOG_QUEUE_DEPTH        32U
#define SYSLOG_TASK_STACK_BYTES   3072U
#define SYSLOG_TASK_PRIO          (tskIDLE_PRIORITY + 1U)
#define SYSLOG_DNS_REFRESH_US     (60LL * 1000000LL)
#define SYSLOG_DNS_RETRY_US       (5LL * 1000000LL)
#define SYSLOG_DEFAULT_PORT       514U
#define SYSLOG_HOSTNAME_MAX       64U
#define SYSLOG_APP_NAME           "dks-bridge"

typedef struct {
    uint8_t severity;
    char line[DKS_SYSLOG_MAX_LINE];
} syslog_queue_item_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t s_queue = NULL;
static TaskHandle_t s_task = NULL;
/* Shared enqueue item (516 B) lives in .bss instead of every ESP_LOG caller's
 * stack; s_item_mutex serialises it. Created before the queue in init. */
static syslog_queue_item_t s_item;
static StaticSemaphore_t s_item_mutex_buf;
static SemaphoreHandle_t s_item_mutex = NULL;

static bool s_enabled = false;
static char s_host[SYSLOG_SINK_HOST_MAX] = {0};
static uint16_t s_port = SYSLOG_DEFAULT_PORT;
static char s_hostname[SYSLOG_HOSTNAME_MAX] = "dks-bridge";
static uint32_t s_cfg_gen = 0U;

static uint32_t s_sent = 0U;
static uint32_t s_dropped = 0U;
static uint32_t s_errors = 0U;

static void copy_str_trunc(char *dst, size_t dst_cap, const char *src, const char *fallback)
{
    if (dst_cap == 0U) {
        return;
    }
    const char *use = (src && src[0] != '\0') ? src : fallback;
    if (!use) {
        dst[0] = '\0';
        return;
    }
    (void)snprintf(dst, dst_cap, "%s", use);
}

static bool resolve_ipv4(const char *host, struct in_addr *out_addr)
{
    if (!host || host[0] == '\0' || !out_addr) {
        return false;
    }

    if (inet_pton(AF_INET, host, out_addr) == 1) {
        return true;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;

    struct addrinfo *res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
        return false;
    }

    bool ok = false;
    if (res->ai_family == AF_INET && res->ai_addrlen >= sizeof(struct sockaddr_in)) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)res->ai_addr;
        *out_addr = sin->sin_addr;
        ok = true;
    }

    freeaddrinfo(res);
    return ok;
}

static void syslog_sender_task(void *arg)
{
    (void)arg;

    int sock = -1;
    uint32_t cached_gen = 0U;
    bool has_cached_ip = false;
    struct in_addr cached_ip = {0};
    int64_t last_resolve_us = 0LL;
    int64_t last_fail_us = 0LL;

    syslog_queue_item_t item;
    char pkt[DKS_SYSLOG_MAX_LINE];

    for (;;) {
        if (xQueueReceive(s_queue, &item, pdMS_TO_TICKS(5000)) != pdTRUE) {
            continue;
        }

        bool enabled = false;
        char host[SYSLOG_SINK_HOST_MAX];
        uint16_t port = SYSLOG_DEFAULT_PORT;
        char hostname[SYSLOG_HOSTNAME_MAX];
        uint32_t cfg_gen = 0U;

        portENTER_CRITICAL(&s_lock);
        enabled = s_enabled;
        memcpy(host, s_host, sizeof(host));
        port = s_port;
        memcpy(hostname, s_hostname, sizeof(hostname));
        cfg_gen = s_cfg_gen;
        portEXIT_CRITICAL(&s_lock);

        if (!enabled || host[0] == '\0') {
            if (sock >= 0) {
                close(sock);
                sock = -1;
            }
            portENTER_CRITICAL(&s_lock);
            s_dropped++;
            portEXIT_CRITICAL(&s_lock);
            continue;
        }

        int64_t now_us = esp_timer_get_time();
        if (cfg_gen != cached_gen) {
            has_cached_ip = false;
            cached_gen = cfg_gen;
            last_fail_us = 0LL;
        }

        if (!has_cached_ip || (now_us - last_resolve_us) >= SYSLOG_DNS_REFRESH_US) {
            if (has_cached_ip || last_fail_us == 0LL || (now_us - last_fail_us) >= SYSLOG_DNS_RETRY_US) {
                struct in_addr resolved;
                if (resolve_ipv4(host, &resolved)) {
                    cached_ip = resolved;
                    has_cached_ip = true;
                    last_resolve_us = now_us;
                    last_fail_us = 0LL;
                } else {
                    last_fail_us = now_us;
                    if (!has_cached_ip) {
                        portENTER_CRITICAL(&s_lock);
                        s_errors++;
                        portEXIT_CRITICAL(&s_lock);
                        continue;
                    }
                }
            } else {
                portENTER_CRITICAL(&s_lock);
                s_errors++;
                portEXIT_CRITICAL(&s_lock);
                continue;
            }
        }

        if (sock < 0) {
            sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (sock < 0) {
                portENTER_CRITICAL(&s_lock);
                s_errors++;
                portEXIT_CRITICAL(&s_lock);
                continue;
            }
        }

        int64_t epoch_s = (int64_t)time(NULL);
        size_t pkt_len = dks_syslog_format(
            pkt, sizeof(pkt),
            DKS_SYSLOG_FACILITY_LOCAL0,
            item.severity,
            epoch_s,
            hostname,
            SYSLOG_APP_NAME,
            item.line);

        if (pkt_len == 0U) {
            continue;
        }

        struct sockaddr_in dest;
        memset(&dest, 0, sizeof(dest));
        dest.sin_family = AF_INET;
        dest.sin_port = htons(port);
        dest.sin_addr = cached_ip;

        ssize_t sent = sendto(sock, pkt, pkt_len, 0,
                              (const struct sockaddr *)&dest, sizeof(dest));
        if (sent < 0) {
            int err = errno;
            if (err != EAGAIN && err != EWOULDBLOCK && err != ENOMEM) {
                close(sock);
                sock = -1;
            }
            portENTER_CRITICAL(&s_lock);
            s_errors++;
            portEXIT_CRITICAL(&s_lock);
        } else {
            portENTER_CRITICAL(&s_lock);
            s_sent++;
            portEXIT_CRITICAL(&s_lock);
        }
    }
}

void syslog_sink_init(void)
{
    if (s_queue != NULL) {
        return;
    }

    if (s_item_mutex == NULL) {
        s_item_mutex = xSemaphoreCreateMutexStatic(&s_item_mutex_buf);
    }
    s_queue = xQueueCreate(SYSLOG_QUEUE_DEPTH, sizeof(syslog_queue_item_t));
    if (!s_queue) {
        return;
    }

    BaseType_t rc = xTaskCreate(
        syslog_sender_task,
        "syslog_sink",
        SYSLOG_TASK_STACK_BYTES,
        NULL,
        SYSLOG_TASK_PRIO,
        &s_task);
    if (rc != pdPASS) {
        vQueueDelete(s_queue);
        s_queue = NULL;
        s_task = NULL;
    }
}

void syslog_sink_configure(bool enabled, const char *host, uint16_t port, const char *hostname)
{
    portENTER_CRITICAL(&s_lock);
    s_enabled = enabled;
    copy_str_trunc(s_host, sizeof(s_host), host, "");
    s_port = (port == 0U) ? SYSLOG_DEFAULT_PORT : port;
    copy_str_trunc(s_hostname, sizeof(s_hostname), hostname, "dks-bridge");
    s_cfg_gen++;
    portEXIT_CRITICAL(&s_lock);
}

void syslog_sink_enqueue(uint8_t severity, const char *line)
{
    if (!line || line[0] == '\0') {
        return;
    }
    if (xPortInIsrContext()) {
        return;
    }

    portENTER_CRITICAL(&s_lock);
    bool ready = (s_enabled && s_queue != NULL);
    if (!ready) {
        s_dropped++;
    }
    portEXIT_CRITICAL(&s_lock);

    if (!ready) {
        return;
    }

    bool sent = false;
    if (s_item_mutex != NULL && xSemaphoreTake(s_item_mutex, 0) == pdTRUE) {
        s_item.severity = severity;
        (void)snprintf(s_item.line, sizeof(s_item.line), "%s", line);
        sent = (xQueueSend(s_queue, &s_item, 0) == pdTRUE);
        xSemaphoreGive(s_item_mutex);
    }
    if (!sent) {
        portENTER_CRITICAL(&s_lock);
        s_dropped++;
        portEXIT_CRITICAL(&s_lock);
    }
}

void syslog_sink_get_status(syslog_sink_status_t *out)
{
    if (!out) {
        return;
    }

    portENTER_CRITICAL(&s_lock);
    out->enabled = s_enabled;
    memcpy(out->host, s_host, sizeof(out->host));
    out->port = s_port;
    out->sent = s_sent;
    out->dropped = s_dropped;
    out->errors = s_errors;
    portEXIT_CRITICAL(&s_lock);
}

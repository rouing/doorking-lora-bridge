#include "restart_gate.h"

#include <stdatomic.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "usb_serial_host.h"
#include "ws_bridge.h"

static const char *TAG = "restart_gate";

static atomic_bool s_restart_pending = ATOMIC_VAR_INIT(false);

static dks_port_state_t current_port_state(void)
{
    if (usb_serial_host_txn_active()) {
        return DKS_PORT_RCT;
    }
    if (ws_bridge_is_session_active()) {
        return DKS_PORT_SESSION;
    }
    return DKS_PORT_FREE;
}

bool dks_restart_gate_is_pending(void)
{
    return atomic_load(&s_restart_pending);
}

dks_restart_action_t dks_restart_gate_check(dks_restart_kind_t kind)
{
    return dks_restart_decide(kind, current_port_state());
}

dks_restart_action_t dks_restart_gate_reserve(dks_restart_kind_t kind)
{
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_restart_pending, &expected, true)) {
        return DKS_RESTART_REFUSE_BUSY;
    }

    dks_restart_action_t act = dks_restart_gate_check(kind);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
        atomic_store(&s_restart_pending, false);
        return act;
    }
    return act;
}

void dks_restart_gate_release(void)
{
    atomic_store(&s_restart_pending, false);
}

static esp_err_t restart_exec_reserved(dks_restart_reason_t reason,
                                       dks_restart_kind_t kind,
                                       dks_pre_restart_cb_t pre_restart_cb)
{
    dks_restart_action_t act = dks_restart_gate_check(kind);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
        atomic_store(&s_restart_pending, false);
        ESP_LOGW(TAG, "Restart refused (reason=%d, kind=%d, action=%d)",
                 (int)reason, (int)kind, (int)act);
        return ESP_ERR_INVALID_STATE;
    }

    while (act == DKS_RESTART_WAIT_RCT) {
        ESP_LOGI(TAG, "Restart waiting for active serial port transaction/session (reason=%d)",
                 (int)reason);
        (void)esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(1000));
        act = dks_restart_gate_check(kind);
    }

    if (pre_restart_cb != NULL) {
        pre_restart_cb();
    }

    if (reason == DKS_RESTART_REASON_RESET_SETTINGS ||
        reason == DKS_RESTART_REASON_FACTORY_RESET) {
        ws_bridge_clear_rtc_backoff();
    } else {
        ws_bridge_flush_rtc_state();
    }
    ESP_LOGW(TAG, "Restarting system (reason=%d, kind=%d)", (int)reason, (int)kind);
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
    return ESP_OK;
}

esp_err_t dks_restart_with_hook(dks_restart_reason_t reason,
                                dks_restart_kind_t kind,
                                dks_pre_restart_cb_t pre_restart_cb)
{
    bool expected = false;
    bool we_reserved = atomic_compare_exchange_strong(&s_restart_pending, &expected, true);
    if (!we_reserved) {
        ESP_LOGW(TAG, "Restart already pending; refusing concurrent restart (reason=%d, kind=%d)",
                 (int)reason, (int)kind);
        return ESP_ERR_INVALID_STATE;
    }

    return restart_exec_reserved(reason, kind, pre_restart_cb);
}

void dks_restart_force_now(dks_restart_reason_t reason)
{
    /* Last-resort path (e.g. hung teardown): the link is already cut, so skip the
     * AD-38 wait/refuse policy. Still the single esp_restart() caller. */
    atomic_store(&s_restart_pending, true);
    ESP_LOGE(TAG, "Forcing immediate restart (reason=%d)", (int)reason);
    ws_bridge_flush_rtc_state();
    esp_restart();
}

esp_err_t dks_restart(dks_restart_reason_t reason, dks_restart_kind_t kind)
{
    return dks_restart_with_hook(reason, kind, NULL);
}

typedef struct {
    dks_restart_reason_t reason;
    dks_restart_kind_t kind;
    uint32_t delay_ms;
} restart_sched_arg_t;

static void restart_sched_task(void *arg)
{
    restart_sched_arg_t *ctx = (restart_sched_arg_t *)arg;
    dks_restart_reason_t reason = ctx->reason;
    dks_restart_kind_t kind = ctx->kind;
    uint32_t delay_ms = ctx->delay_ms;
    free(ctx);

    if (delay_ms > 0U) {
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
    (void)restart_exec_reserved(reason, kind, NULL);
    vTaskDelete(NULL);
}

esp_err_t dks_restart_gate_commit_ms(dks_restart_reason_t reason, uint32_t delay_ms)
{
    restart_sched_arg_t *arg = (restart_sched_arg_t *)malloc(sizeof(restart_sched_arg_t));
    if (!arg) {
        atomic_store(&s_restart_pending, false);
        return ESP_ERR_NO_MEM;
    }
    arg->reason = reason;
    arg->kind = DKS_RESTART_TIMER;
    arg->delay_ms = delay_ms;

    if (xTaskCreate(restart_sched_task, "dks_restart", 4096, arg, 6, NULL) != pdPASS) {
        free(arg);
        atomic_store(&s_restart_pending, false);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t dks_restart_schedule_ms(dks_restart_reason_t reason,
                                  dks_restart_kind_t kind,
                                  uint32_t delay_ms)
{
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_restart_pending, &expected, true)) {
        return ESP_ERR_INVALID_STATE;
    }

    dks_restart_action_t act = dks_restart_gate_check(kind);
    if (act == DKS_RESTART_REFUSE_SESSION_OPEN || act == DKS_RESTART_REFUSE_BUSY) {
        atomic_store(&s_restart_pending, false);
        return ESP_ERR_INVALID_STATE;
    }

    restart_sched_arg_t *arg = (restart_sched_arg_t *)malloc(sizeof(restart_sched_arg_t));
    if (!arg) {
        return restart_exec_reserved(reason, kind, NULL);
    }
    arg->reason = reason;
    arg->kind = kind;
    arg->delay_ms = delay_ms;

    if (xTaskCreate(restart_sched_task, "dks_restart", 4096, arg, 6, NULL) != pdPASS) {
        free(arg);
        return restart_exec_reserved(reason, kind, NULL);
    }
    return ESP_OK;
}

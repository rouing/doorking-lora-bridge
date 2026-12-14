#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef CONFIG_APP_RETRIEVE_LEN_ELF_SHA
#define DIAG_ELF_SHA256_SZ (CONFIG_APP_RETRIEVE_LEN_ELF_SHA + 1)
#else
#define DIAG_ELF_SHA256_SZ 17
#endif

typedef struct {
    bool has_crash;
    char exc_task[16];
    uint32_t exc_pc;
    uint32_t ex_cause;
    char app_elf_sha256[DIAG_ELF_SHA256_SZ];
} diag_crash_summary_t;

typedef struct {
    const char *name;
    uint32_t high_water_mark_bytes;
} diag_task_hwm_t;

typedef struct {
    size_t internal_free_bytes;
    size_t internal_min_free_bytes;
    size_t spiram_free_bytes;
    size_t spiram_min_free_bytes;
} diag_heap_info_t;

typedef struct {
    const char *key_source;
    bool flash_encryption_enabled;
    bool nvs_encrypted;
} diag_security_t;

/* Check core dump flash partition at boot and cache summary in RAM (does NOT erase yet). */
void diag_init(void);

/* Copy cached crash summary to *out; if consume is true, clear cache and schedule flash erase. */
bool diag_get_crash_summary(diag_crash_summary_t *out, bool consume);

/* Erase core dump from flash outside s_diag_mutex if a consumed summary scheduled it. */
void diag_poll_pending_erase(void);

/* Query uxTaskGetStackHighWaterMark() for app and system tasks (skipping absent tasks). */
size_t diag_stack_report(diag_task_hwm_t *out, size_t max_entries);

/* Query free & minimum free heap in internal SRAM and PSRAM. */
void diag_heap(diag_heap_info_t *out);

/* Human-readable esp_reset_reason() string. */
const char *diag_reset_reason(void);

/* Runtime security summary (key_source, flash_encryption_enabled, nvs_encrypted). */
void diag_security_summary(diag_security_t *out);

#ifdef __cplusplus
}
#endif

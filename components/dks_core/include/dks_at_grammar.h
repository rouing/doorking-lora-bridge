#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dks_at_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_AT_CMD_MAX_LEN 48
#define DKS_AT_MAX_CMDS 8
#define DKS_AT_BUDGET_BASE_MS 7300U         /* Enter 1500 + silence 300 + Exit 1000 + settle 4500 */
#define DKS_AT_BUDGET_ECHO_CONFIRM_MS 1800U /* Second probe 1500 + silence 300 when entry_reply == "+++\r\n" */
#define DKS_AT_BUDGET_MAX_MS 20000U
#define DKS_AT_TIMEOUT_STD_MS 1000U
#define DKS_AT_TIMEOUT_LONG_MS 2000U

/**
 * Validate and normalize a single AT command against the RC-9 allow-list.
 * - Max 48 chars, uppercases ASCII a-z, allows only [A-Z0-9+=?",].
 * - Rejects CR/LF/spaces/control chars, AT+EXIT, +++, ATE*, AT+ALLP*, AT+RESTORE*, AT+BAUD=...
 * - Bare form: AT+VER, AT+HELP (2000 ms).
 * - Query form: AT+<NAME>? if NAME is in allow-list or BAUD, and profile_has_query (1000 ms).
 * - Set form: AT+<NAME>=<value> with strict range/literal checks (1000 ms).
 */
bool dks_at_validate_cmd(const char *raw_cmd, const dks_at_profile_t *profile, char *norm_out, size_t norm_size,
                         uint32_t *timeout_ms_out);

/**
 * Validate up to DKS_AT_MAX_CMDS commands and verify total RCT time budget <= 20,000 ms.
 * On failure, returns false and sets *bad_index_out (if non-NULL) to the first failing index.
 */
bool dks_at_check_budget(const char *const *cmds, size_t count, const dks_at_profile_t *profile, size_t *bad_index_out);

#ifdef __cplusplus
}
#endif

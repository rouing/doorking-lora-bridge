#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_AT_PROFILE_MAX_QUERIES 20

typedef struct {
    const char *entry_reply;
    const char *already_in_at_reply;
    const char *ok_reply;
    const char *err_reply;
    const char *exit_reply;
    const char *query_names[DKS_AT_PROFILE_MAX_QUERIES];
    size_t query_count;
    bool verified;
    const char *bench_id;
} dks_at_profile_t;

/**
 * Returns the compiled-in default radio AT profile.
 * verified is false unless CONFIG_DKS_RADIO_PROFILE_VERIFIED is defined and non-zero.
 */
const dks_at_profile_t *dks_at_profile_default(void);

/**
 * Validates that a profile is verified, has a non-empty bench_id,
 * has non-empty ok/err/exit replies, and has a non-empty entry_reply
 * that is NOT purely a prefix or echo of "+++\r\n".
 */
bool dks_at_profile_validate(const dks_at_profile_t *p);

/**
 * Returns true if the profile lists `name` in query_names.
 */
bool dks_at_profile_has_query(const dks_at_profile_t *p, const char *name);

#ifdef __cplusplus
}
#endif

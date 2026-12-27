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
 */
const dks_at_profile_t *dks_at_profile_default(void);

/**
 * Returns true if the profile's entry_reply is the exact trigger echo "+++\r\n",
 * which requires a second "+++\r\n" probe confirming already_in_at_reply in at_txn.
 */
bool dks_at_profile_entry_is_echo(const dks_at_profile_t *p);

/**
 * Validates that a profile is verified, has a non-empty bench_id,
 * has non-empty ok/err/exit replies, and has a non-empty entry_reply.
 * Partial trigger prefixes are rejected; exact "+++\r\n" entry_reply is accepted
 * only when paired with a non-empty, non-echo already_in_at_reply for two-step proof.
 */
bool dks_at_profile_validate(const dks_at_profile_t *p);

/**
 * Returns true if the profile lists `name` in query_names.
 */
bool dks_at_profile_has_query(const dks_at_profile_t *p, const char *name);

#ifdef __cplusplus
}
#endif

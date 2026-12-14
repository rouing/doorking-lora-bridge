#include "dks_at_profile.h"
#include <string.h>

#if (defined(DKS_RADIO_PROFILE_VERIFIED) && DKS_RADIO_PROFILE_VERIFIED) || \
    (defined(CONFIG_DKS_RADIO_PROFILE_VERIFIED) && (CONFIG_DKS_RADIO_PROFILE_VERIFIED != 0))
#  if !defined(DKS_AT_PROFILE_BENCH_ID)
#    error "CONFIG_DKS_RADIO_PROFILE_VERIFIED requires DKS_AT_PROFILE_BENCH_ID to be defined"
#  endif
#  define DKS_AT_ENTRY_REPLY         ""
#  define DKS_AT_ALREADY_IN_AT_REPLY ""
#  define DKS_AT_OK_REPLY            ""
#  define DKS_AT_ERR_REPLY           ""
#  define DKS_AT_EXIT_REPLY          ""
_Static_assert(sizeof(DKS_AT_PROFILE_BENCH_ID) > 1,
               "DKS_AT_PROFILE_BENCH_ID must be non-empty when CONFIG_DKS_RADIO_PROFILE_VERIFIED is enabled");
_Static_assert(sizeof(DKS_AT_ENTRY_REPLY) > 1 && sizeof(DKS_AT_OK_REPLY) > 1 &&
               sizeof(DKS_AT_ERR_REPLY) > 1 && sizeof(DKS_AT_EXIT_REPLY) > 1,
               "verified radio profile requires non-empty replies");
#else
#  define DKS_AT_ENTRY_REPLY         ""
#  define DKS_AT_ALREADY_IN_AT_REPLY ""
#  define DKS_AT_OK_REPLY            ""
#  define DKS_AT_ERR_REPLY           ""
#  define DKS_AT_EXIT_REPLY          ""
#endif

static bool is_trigger_echo_or_prefix(const char *s)
{
    static const char k_trigger[] = "+++\r\n";
    if (s == NULL || s[0] == '\0') {
        return true;
    }
    size_t len = strlen(s);
    if (len <= sizeof(k_trigger) - 1U && memcmp(s, k_trigger, len) == 0) {
        return true;
    }
    if (strcmp(s, "+++\n") == 0) {
        return true;
    }
    return false;
}

static const dks_at_profile_t s_default_profile = {
    .entry_reply = DKS_AT_ENTRY_REPLY,
    .already_in_at_reply = DKS_AT_ALREADY_IN_AT_REPLY,
    .ok_reply = DKS_AT_OK_REPLY,
    .err_reply = DKS_AT_ERR_REPLY,
    .exit_reply = DKS_AT_EXIT_REPLY,
    .query_names = {NULL},
    .query_count = 0,
#if (defined(DKS_RADIO_PROFILE_VERIFIED) && DKS_RADIO_PROFILE_VERIFIED) || \
    (defined(CONFIG_DKS_RADIO_PROFILE_VERIFIED) && (CONFIG_DKS_RADIO_PROFILE_VERIFIED != 0))
    .verified = true,
    .bench_id = DKS_AT_PROFILE_BENCH_ID,
#else
    .verified = false,
    .bench_id = NULL,
#endif
};

const dks_at_profile_t *dks_at_profile_default(void)
{
    return &s_default_profile;
}

bool dks_at_profile_validate(const dks_at_profile_t *p)
{
    if (p == NULL || !p->verified) {
        return false;
    }
    if (p->bench_id == NULL || p->bench_id[0] == '\0') {
        return false;
    }
    if (is_trigger_echo_or_prefix(p->entry_reply)) {
        return false;
    }
    if (p->already_in_at_reply != NULL && p->already_in_at_reply[0] != '\0' &&
        is_trigger_echo_or_prefix(p->already_in_at_reply)) {
        return false;
    }
    if (p->ok_reply == NULL || p->ok_reply[0] == '\0') {
        return false;
    }
    if (p->err_reply == NULL || p->err_reply[0] == '\0') {
        return false;
    }
    if (p->exit_reply == NULL || p->exit_reply[0] == '\0') {
        return false;
    }
    if (p->query_count > DKS_AT_PROFILE_MAX_QUERIES) {
        return false;
    }
    for (size_t i = 0; i < p->query_count; i++) {
        if (p->query_names[i] == NULL || p->query_names[i][0] == '\0') {
            return false;
        }
    }
    return true;
}

bool dks_at_profile_has_query(const dks_at_profile_t *p, const char *name)
{
    if (p == NULL || name == NULL || name[0] == '\0') {
        return false;
    }
    size_t count = p->query_count;
    if (count > DKS_AT_PROFILE_MAX_QUERIES) {
        count = DKS_AT_PROFILE_MAX_QUERIES;
    }
    for (size_t i = 0; i < count; i++) {
        if (p->query_names[i] != NULL && strcmp(p->query_names[i], name) == 0) {
            return true;
        }
    }
    return false;
}

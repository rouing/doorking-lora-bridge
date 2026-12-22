#include "dks_at_profile.h"
#include <string.h>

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
    .entry_reply = "",
    .already_in_at_reply = "",
    .ok_reply = "",
    .err_reply = "",
    .exit_reply = "",
    .query_names = {NULL},
    .query_count = 0,
    .verified = false,
    .bench_id = NULL,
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

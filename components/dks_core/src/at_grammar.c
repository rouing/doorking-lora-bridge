#include "dks_at_grammar.h"
#include <string.h>

typedef struct {
    const char *name;
    bool allow_set;
    uint32_t min_val;
    uint32_t max_val;
    bool is_comm;
} at_param_spec_t;

/* Ranges match Waveshare USB-TO-LoRa-HF-B V1.2 firmware:
 * - NETID is a uint8_t (0..255).
 * - TXCH/RXCH clamp at <= 81 (850 + ch MHz -> 850..931 MHz).
 * - KEY must stay 0: non-zero AT+KEY pads TX payloads to 16-byte AES-128-CBC blocks without
 *   storing true length and emits all padding bytes to UART on RX, corrupting Series 30 frames. */
static const at_param_spec_t k_settable_params[] = {
    {"SF", true, 7U, 12U, false},   {"BW", true, 0U, 2U, false},       {"CR", true, 1U, 4U, false},
    {"PWR", true, 10U, 22U, false}, {"NETID", true, 0U, 255U, false},  {"LBT", true, 0U, 1U, false},
    {"MODE", true, 1U, 1U, false},  {"TXCH", true, 0U, 81U, false},    {"RXCH", true, 0U, 81U, false},
    {"RSSI", true, 0U, 0U, false},  {"ADDR", true, 0U, 65535U, false}, {"KEY", true, 0U, 0U, false},
    {"COMM", true, 0U, 0U, true},
};

static bool is_allowed_char(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return true;
    }
    if (c >= '0' && c <= '9') {
        return true;
    }
    return c == '+' || c == '=' || c == '?' || c == '"' || c == ',';
}

static bool parse_strict_u32(const char *s, uint32_t min_v, uint32_t max_v)
{
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    /* Reject leading zeros except single "0" */
    if (s[0] == '0' && s[1] != '\0') {
        return false;
    }
    uint64_t val = 0;
    for (size_t i = 0; s[i] != '\0'; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        val = val * 10ULL + (uint64_t)(s[i] - '0');
        if (val > (uint64_t)max_v) {
            return false;
        }
    }
    return val >= (uint64_t)min_v && val <= (uint64_t)max_v;
}

static const at_param_spec_t *find_param(const char *name)
{
    size_t n = sizeof(k_settable_params) / sizeof(k_settable_params[0]);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(k_settable_params[i].name, name) == 0) {
            return &k_settable_params[i];
        }
    }
    return NULL;
}

bool dks_at_validate_cmd(const char *raw_cmd, const dks_at_profile_t *profile, char *norm_out, size_t norm_size,
                         uint32_t *timeout_ms_out)
{
    if (raw_cmd == NULL || raw_cmd[0] == '\0') {
        return false;
    }

    char norm[DKS_AT_CMD_MAX_LEN + 1];
    size_t len = 0U;
    for (; raw_cmd[len] != '\0'; len++) {
        if (len >= DKS_AT_CMD_MAX_LEN) {
            return false;
        }
        char c = raw_cmd[len];
        if (c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
        if (!is_allowed_char(c)) {
            return false;
        }
        norm[len] = c;
    }
    norm[len] = '\0';

    /* Refuse +++, ATE*, and anything not starting with AT+ */
    if (len < 3U || strncmp(norm, "+++", 3) == 0 || strncmp(norm, "ATE", 3) == 0) {
        return false;
    }
    if (strncmp(norm, "AT+", 3) != 0) {
        return false;
    }

    const char *body = norm + 3;
    if (body[0] == '\0') {
        return false;
    }

    /* Explicitly refused prefixes (REBOOT/PORT are also outside the allow-list) */
    if (strcmp(body, "EXIT") == 0 || strncmp(body, "EXIT=", 5) == 0 || strncmp(body, "EXIT?", 5) == 0 ||
        strncmp(body, "REBOOT", 6) == 0 || strncmp(body, "PORT", 4) == 0 || strncmp(body, "ALLP", 4) == 0 ||
        strncmp(body, "RESTORE", 7) == 0) {
        return false;
    }

    uint32_t timeout_ms = 0U;

    /* Bare form: VER and HELP only */
    if (strcmp(body, "VER") == 0 || strcmp(body, "HELP") == 0) {
        timeout_ms = DKS_AT_TIMEOUT_LONG_MS;
    } else {
        const char *qmark = strchr(body, '?');
        const char *eq = strchr(body, '=');

        if (qmark != NULL && eq == NULL) {
            /* Query form: AT+<NAME>? with '?' as the final character */
            if (qmark[1] != '\0' || qmark == body) {
                return false;
            }
            char name[DKS_AT_CMD_MAX_LEN + 1];
            size_t name_len = (size_t)(qmark - body);
            memcpy(name, body, name_len);
            name[name_len] = '\0';

            if (find_param(name) == NULL && strcmp(name, "BAUD") != 0) {
                return false;
            }
            if (!dks_at_profile_has_query(profile, name)) {
                return false;
            }
            timeout_ms = DKS_AT_TIMEOUT_STD_MS;
        } else if (eq != NULL && qmark == NULL) {
            /* Set form: AT+<NAME>=<value> */
            if (eq == body || eq[1] == '\0') {
                return false;
            }
            char name[DKS_AT_CMD_MAX_LEN + 1];
            size_t name_len = (size_t)(eq - body);
            memcpy(name, body, name_len);
            name[name_len] = '\0';

            const char *val = eq + 1;
            const at_param_spec_t *spec = find_param(name);
            if (spec == NULL || !spec->allow_set) {
                return false;
            }
            if (spec->is_comm) {
                if (strcmp(val, "\"8N1\"") != 0) {
                    return false;
                }
            } else {
                if (!parse_strict_u32(val, spec->min_val, spec->max_val)) {
                    return false;
                }
            }
            timeout_ms = DKS_AT_TIMEOUT_STD_MS;
        } else {
            return false;
        }
    }

    if (norm_out != NULL) {
        if (norm_size <= len) {
            return false;
        }
        memcpy(norm_out, norm, len + 1U);
    }
    if (timeout_ms_out != NULL) {
        *timeout_ms_out = timeout_ms;
    }
    return true;
}

bool dks_at_check_budget(const char *const *cmds, size_t count, const dks_at_profile_t *profile, size_t *bad_index_out)
{
    if (count > DKS_AT_MAX_CMDS) {
        if (bad_index_out != NULL) {
            *bad_index_out = DKS_AT_MAX_CMDS;
        }
        return false;
    }
    if (count > 0U && cmds == NULL) {
        if (bad_index_out != NULL) {
            *bad_index_out = 0U;
        }
        return false;
    }

    uint32_t total_ms =
        DKS_AT_BUDGET_BASE_MS + (dks_at_profile_entry_is_echo(profile) ? DKS_AT_BUDGET_ECHO_CONFIRM_MS : 0U);
    for (size_t i = 0U; i < count; i++) {
        uint32_t cmd_ms = 0U;
        if (!dks_at_validate_cmd(cmds[i], profile, NULL, 0U, &cmd_ms)) {
            if (bad_index_out != NULL) {
                *bad_index_out = i;
            }
            return false;
        }
        total_ms += cmd_ms;
        if (total_ms > DKS_AT_BUDGET_MAX_MS) {
            if (bad_index_out != NULL) {
                *bad_index_out = i;
            }
            return false;
        }
    }
    return true;
}

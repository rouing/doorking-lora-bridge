#include "dks_backoff.h"

uint32_t dks_backoff_apply_jitter_20pct(uint32_t base_s, dks_rand_u32_fn rng, void *rng_ctx)
{
    if (!rng) {
        return base_s < 1U ? 1U : base_s;
    }
    uint32_t pct = 80U + (rng(rng_ctx) % 41U);
    uint32_t res = (base_s * pct + 50U) / 100U;
    return res < 1U ? 1U : res;
}

uint32_t dks_backoff_compute(uint16_t close_code,
                             int32_t http_status,
                             uint32_t *exp_backoff_s,
                             dks_rand_u32_fn rng,
                             void *rng_ctx)
{
    uint32_t local_exp = DKS_BACKOFF_MIN_S;
    if (!exp_backoff_s) {
        exp_backoff_s = &local_exp;
    }
    if (*exp_backoff_s < DKS_BACKOFF_MIN_S) {
        *exp_backoff_s = DKS_BACKOFF_MIN_S;
    }

    switch (close_code) {
    case 1000U:
        *exp_backoff_s = DKS_BACKOFF_MIN_S;
        return 1U;
    case 1001U:
    case 1012U: {
        *exp_backoff_s = DKS_BACKOFF_MIN_S;
        uint32_t r = rng ? (rng(rng_ctx) % 9U) : 0U;
        return 2U + r; /* 2..10 s */
    }
    case 1008U:
    case 1009U:
    case 1013U:
    case 4009U:
        *exp_backoff_s = DKS_BACKOFF_MIN_S;
        return 60U;
    case 4001U:
    case 4004U:
        *exp_backoff_s = DKS_BACKOFF_MIN_S;
        return 300U;
    case 4002U:
        *exp_backoff_s = DKS_BACKOFF_MIN_S;
        return 30U;
    case 4003U:
        *exp_backoff_s = DKS_BACKOFF_MIN_S;
        return 3600U;
    default:
        break;
    }

    if (http_status >= 300 && http_status <= 399) {
        *exp_backoff_s = DKS_BACKOFF_MIN_S;
        return 1800U;
    }

    switch (http_status) {
    case 400:
        *exp_backoff_s = DKS_BACKOFF_MIN_S;
        return 300U;
    case 403:
    case 404:
        *exp_backoff_s = DKS_BACKOFF_MIN_S;
        return 1800U;
    case 429:
    case 503:
        *exp_backoff_s = DKS_BACKOFF_MIN_S;
        return 60U;
    default:
        break;
    }

    uint32_t delay_s = dks_backoff_apply_jitter_20pct(*exp_backoff_s, rng, rng_ctx);
    uint32_t next_s = (*exp_backoff_s <= (DKS_BACKOFF_MAX_S / 2U))
                          ? (*exp_backoff_s * 2U)
                          : DKS_BACKOFF_MAX_S;
    *exp_backoff_s = next_s;
    return delay_s;
}

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t dks_crt_bundle_attach(void *conf);
void clock_trust_boot(void);
bool clock_trust_on_welcome(int64_t server_time_s);
void clock_trust_on_disconnect(void);

#ifdef __cplusplus
}
#endif

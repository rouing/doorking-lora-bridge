#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint32_t dks_crc32_ieee(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

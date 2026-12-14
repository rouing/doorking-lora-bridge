#pragma once

#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_DKS_EXT_LED_GPIO >= 0
void ext_led_start(void);
void ext_led_blink_new_id(void);
#else
static inline void ext_led_start(void) {}
static inline void ext_led_blink_new_id(void) {}
#endif

#ifdef __cplusplus
}
#endif

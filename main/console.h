#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t console_init(void);
void console_on_ws_console_auth_message(const char *msg_type, const char *json_str);
void console_on_ws_disconnect(void);

#ifdef __cplusplus
}
#endif

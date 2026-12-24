#pragma once

#include <stdbool.h>
#include "esp_err.h"

esp_err_t net_manager_start(void);
void      net_manager_enter_ap_setup(void);
bool      net_manager_is_ap_mode(void);
bool      net_send_device_action(const char *action);

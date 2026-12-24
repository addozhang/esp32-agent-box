#pragma once

#include <stdbool.h>
#include "esp_err.h"

esp_err_t usb_transport_start(void);
bool      usb_transport_is_connected(void);
bool      usb_transport_send_action(const char *action);

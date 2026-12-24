#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    bool     pressed;
    uint16_t x;
    uint16_t y;
    uint8_t  points;
} touch_point_t;

esp_err_t board_touch_init(void);
bool      board_touch_is_ready(void);
bool      board_touch_read(touch_point_t *out);

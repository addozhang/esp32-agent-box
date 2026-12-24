#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    uint16_t als;
    uint16_t ps;
    uint16_t ir;
    bool     obj_detected;
    bool     ir_overflow;
} board_ap3216c_sample_t;

esp_err_t board_ap3216c_init(void);
bool      board_ap3216c_is_ready(void);
esp_err_t board_ap3216c_read(board_ap3216c_sample_t *out);

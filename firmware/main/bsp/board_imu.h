#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    float ax_g;
    float ay_g;
    float az_g;
    float gx_dps;
    float gy_dps;
    float gz_dps;
} board_imu_sample_t;

esp_err_t board_imu_init(void);
bool      board_imu_is_ready(void);
esp_err_t board_imu_read(board_imu_sample_t *out);

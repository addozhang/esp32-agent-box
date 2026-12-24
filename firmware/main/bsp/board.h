#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

typedef enum {
    BOARD_AUDIO_CODEC_NS4168 = 0,
    BOARD_AUDIO_CODEC_ES8311 = 1,
} board_audio_codec_t;

esp_err_t board_init(void);

i2c_master_bus_handle_t board_get_i2c_bus(void);
board_audio_codec_t     board_get_audio_codec_type(void);
const char             *board_get_audio_codec_name(void);

/* XL9555 peripheral controls */
void board_set_backlight(bool on);
bool board_get_backlight(void);
void board_set_amp_enable(bool on);

/* Builtin LED & top keys (K0=GPIO0/BOOT, K1=XL9555 P0.4, K2=XL9555 P0.3) */
void board_set_led(bool on);
bool board_key_k0_pressed(void);
bool board_key_k1_pressed(void);
bool board_key_k2_pressed(void);

/* Backward-compat alias */
static inline bool board_boot_button_pressed(void) { return board_key_k0_pressed(); }

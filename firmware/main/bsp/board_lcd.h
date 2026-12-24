#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* RGB565 helper */
#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

esp_err_t board_lcd_init(void);

/* Returns PSRAM framebuffer pointer (LCD_WIDTH * LCD_HEIGHT RGB565 pixels, native portrait 240x320) */
uint16_t *board_lcd_get_fb(void);

/* Flushes entire framebuffer strip-by-strip via internal RAM DMA buffer */
void board_lcd_flush(void);

/* Flushes only a vertical band [y_start, y_end) (exclusive end, aligned to strips internally) */
void board_lcd_flush_band(int y_start, int y_end);

/* Software 180-degree rotation (safe with ST7789 native MADCTL=0x00 addressing) */
void board_lcd_set_rotate_180(bool rotate_180);
bool board_lcd_get_rotate_180(void);

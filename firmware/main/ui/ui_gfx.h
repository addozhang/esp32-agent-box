#pragma once

#include <stdint.h>
#include "bsp/board_lcd.h"

void     gfx_clear(uint16_t color);
void     gfx_pixel(int x, int y, uint16_t color);
void     gfx_fill_rect(int x, int y, int w, int h, uint16_t color);
void     gfx_draw_rect(int x, int y, int w, int h, int thick, uint16_t color);
void     gfx_fill_circle(int cx, int cy, int r, uint16_t color);
void     gfx_draw_circle_ring(int cx, int cy, int r, uint16_t color);
void     gfx_fill_round_rect(int x, int y, int w, int h, int r, uint16_t color);
void     gfx_draw_round_rect(int x, int y, int w, int h, int r, uint16_t color);
void     gfx_draw_line(int x0, int y0, int x1, int y1, uint16_t color);

/* 5x7 ASCII font with integer scaling */
int      gfx_measure_text(const char *str, int scale);
void     gfx_draw_text(int x, int y, const char *str, int scale, uint16_t color);
void     gfx_draw_text_center(int y, const char *str, int scale, uint16_t color);
void     gfx_draw_text_clipped(int x, int y, int clip_x0, int clip_x1, const char *str, int scale, uint16_t color);

/* 7x12 crisp monospace ASCII font (between scale 1 and scale 2) */
int      gfx_measure_text_md(const char *str);
void     gfx_draw_text_md_clipped(int x, int y, int clip_x0, int clip_x1, const char *str, uint16_t color);

/* MSB-first packed 1-bit monochrome bitmap clipped horizontally to [clip_x0, clip_x1) */
void     gfx_draw_mono1_clipped(int x, int y, int clip_x0, int clip_x1, const uint8_t *bits, int w, int h, uint16_t color);

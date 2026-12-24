#include "ui/ui_gfx.h"
#include "ui/ui_font_md.h"
#include "app_config.h"

#include <stdlib.h>
#include <string.h>

static inline uint16_t *fb_ptr(void) { return board_lcd_get_fb(); }

void gfx_clear(uint16_t color)
{
    uint16_t *fb = fb_ptr();
    if (!fb) return;
    for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; i++) {
        fb[i] = color;
    }
}

void gfx_pixel(int x, int y, uint16_t color)
{
    if (x < 0 || x >= LCD_WIDTH || y < 0 || y >= LCD_HEIGHT) return;
    uint16_t *fb = fb_ptr();
    if (fb) fb[y * LCD_WIDTH + x] = color;
}

void gfx_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    uint16_t *fb = fb_ptr();
    if (!fb || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w; if (x1 > LCD_WIDTH)  x1 = LCD_WIDTH;
    int y1 = y + h; if (y1 > LCD_HEIGHT) y1 = LCD_HEIGHT;
    for (int yy = y0; yy < y1; yy++) {
        uint16_t *row = fb + yy * LCD_WIDTH;
        for (int xx = x0; xx < x1; xx++) row[xx] = color;
    }
}

void gfx_draw_rect(int x, int y, int w, int h, int thick, uint16_t color)
{
    if (w <= 0 || h <= 0 || thick <= 0) return;
    gfx_fill_rect(x, y, w, thick, color);
    gfx_fill_rect(x, y + h - thick, w, thick, color);
    gfx_fill_rect(x, y, thick, h, color);
    gfx_fill_rect(x + w - thick, y, thick, h, color);
}

void gfx_fill_circle(int cx, int cy, int r, uint16_t color)
{
    uint16_t *fb = fb_ptr();
    if (!fb || r <= 0) return;
    int r2 = r * r;
    int y0 = cy - r; if (y0 < 0) y0 = 0;
    int y1 = cy + r; if (y1 >= LCD_HEIGHT) y1 = LCD_HEIGHT - 1;
    int x0 = cx - r; if (x0 < 0) x0 = 0;
    int x1 = cx + r; if (x1 >= LCD_WIDTH) x1 = LCD_WIDTH - 1;
    for (int y = y0; y <= y1; y++) {
        int dy = y - cy;
        uint16_t *row = fb + y * LCD_WIDTH;
        for (int x = x0; x <= x1; x++) {
            int dx = x - cx;
            if (dx * dx + dy * dy <= r2) row[x] = color;
        }
    }
}

void gfx_draw_circle_ring(int cx, int cy, int r, uint16_t color)
{
    uint16_t *fb = fb_ptr();
    if (!fb || r <= 0) return;
    int ri = r - 1;
    int r2o = r * r;
    int r2i = ri * ri;
    int y0 = cy - r; if (y0 < 0) y0 = 0;
    int y1 = cy + r; if (y1 >= LCD_HEIGHT) y1 = LCD_HEIGHT - 1;
    int x0 = cx - r; if (x0 < 0) x0 = 0;
    int x1 = cx + r; if (x1 >= LCD_WIDTH) x1 = LCD_WIDTH - 1;
    for (int y = y0; y <= y1; y++) {
        int dy = y - cy;
        uint16_t *row = fb + y * LCD_WIDTH;
        for (int x = x0; x <= x1; x++) {
            int dx = x - cx;
            int d2 = dx * dx + dy * dy;
            if (d2 <= r2o && d2 >= r2i) row[x] = color;
        }
    }
}

void gfx_fill_round_rect(int x, int y, int w, int h, int r, uint16_t color)
{
    if (w <= 0 || h <= 0) return;
    if (r < 0) r = 0;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r == 0) {
        gfx_fill_rect(x, y, w, h, color);
        return;
    }
    gfx_fill_rect(x + r, y, w - 2 * r, h, color);
    gfx_fill_rect(x, y + r, r, h - 2 * r, color);
    gfx_fill_rect(x + w - r, y + r, r, h - 2 * r, color);
    gfx_fill_circle(x + r, y + r, r, color);
    gfx_fill_circle(x + w - r - 1, y + r, r, color);
    gfx_fill_circle(x + r, y + h - r - 1, r, color);
    gfx_fill_circle(x + w - r - 1, y + h - r - 1, r, color);
}

void gfx_draw_round_rect(int x, int y, int w, int h, int r, uint16_t color)
{
    if (w <= 2 || h <= 2) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    gfx_fill_rect(x + r, y, w - 2 * r, 1, color);
    gfx_fill_rect(x + r, y + h - 1, w - 2 * r, 1, color);
    gfx_fill_rect(x, y + r, 1, h - 2 * r, color);
    gfx_fill_rect(x + w - 1, y + r, 1, h - 2 * r, color);
    for (int dy = 0; dy <= r; dy++) {
        for (int dx = 0; dx <= r; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 <= r * r && d2 >= (r - 1) * (r - 1)) {
                gfx_pixel(x + r - dx, y + r - dy, color);
                gfx_pixel(x + w - 1 - r + dx, y + r - dy, color);
                gfx_pixel(x + r - dx, y + h - 1 - r + dy, color);
                gfx_pixel(x + w - 1 - r + dx, y + h - 1 - r + dy, color);
            }
        }
    }
}

void gfx_draw_line(int x0, int y0, int x1, int y1, uint16_t color)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        gfx_pixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* Compact 5x7 ASCII font (0x20..0x7E), column-major, bit0 = top row */
static const uint8_t FONT5X7[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x00,0x00,0x5F,0x00,0x00}, /* '!' */
    {0x00,0x07,0x00,0x07,0x00}, /* '"' */
    {0x14,0x7F,0x14,0x7F,0x14}, /* '#' */
    {0x24,0x2A,0x7F,0x2A,0x12}, /* '$' */
    {0x23,0x13,0x08,0x64,0x62}, /* '%' */
    {0x36,0x49,0x55,0x22,0x50}, /* '&' */
    {0x00,0x05,0x03,0x00,0x00}, /* ''' */
    {0x00,0x1C,0x22,0x41,0x00}, /* '(' */
    {0x00,0x41,0x22,0x1C,0x00}, /* ')' */
    {0x14,0x08,0x3E,0x08,0x14}, /* '*' */
    {0x08,0x08,0x3E,0x08,0x08}, /* '+' */
    {0x00,0x50,0x30,0x00,0x00}, /* ',' */
    {0x08,0x08,0x08,0x08,0x08}, /* '-' */
    {0x00,0x60,0x60,0x00,0x00}, /* '.' */
    {0x20,0x10,0x08,0x04,0x02}, /* '/' */
    {0x3E,0x51,0x49,0x45,0x3E}, /* '0' */
    {0x00,0x42,0x7F,0x40,0x00}, /* '1' */
    {0x42,0x61,0x51,0x49,0x46}, /* '2' */
    {0x21,0x41,0x45,0x4B,0x31}, /* '3' */
    {0x18,0x14,0x12,0x7F,0x10}, /* '4' */
    {0x27,0x45,0x45,0x45,0x39}, /* '5' */
    {0x3C,0x4A,0x49,0x49,0x30}, /* '6' */
    {0x01,0x71,0x09,0x05,0x03}, /* '7' */
    {0x36,0x49,0x49,0x49,0x36}, /* '8' */
    {0x06,0x49,0x49,0x29,0x1E}, /* '9' */
    {0x00,0x36,0x36,0x00,0x00}, /* ':' */
    {0x00,0x56,0x36,0x00,0x00}, /* ';' */
    {0x08,0x14,0x22,0x41,0x00}, /* '<' */
    {0x14,0x14,0x14,0x14,0x14}, /* '=' */
    {0x00,0x41,0x22,0x14,0x08}, /* '>' */
    {0x02,0x01,0x51,0x09,0x06}, /* '?' */
    {0x32,0x49,0x79,0x41,0x3E}, /* '@' */
    {0x7E,0x11,0x11,0x11,0x7E}, /* 'A' */
    {0x7F,0x49,0x49,0x49,0x36}, /* 'B' */
    {0x3E,0x41,0x41,0x41,0x22}, /* 'C' */
    {0x7F,0x41,0x41,0x22,0x1C}, /* 'D' */
    {0x7F,0x49,0x49,0x49,0x41}, /* 'E' */
    {0x7F,0x09,0x09,0x09,0x01}, /* 'F' */
    {0x3E,0x41,0x49,0x49,0x7A}, /* 'G' */
    {0x7F,0x08,0x08,0x08,0x7F}, /* 'H' */
    {0x00,0x41,0x7F,0x41,0x00}, /* 'I' */
    {0x20,0x40,0x41,0x3F,0x01}, /* 'J' */
    {0x7F,0x08,0x14,0x22,0x41}, /* 'K' */
    {0x7F,0x40,0x40,0x40,0x40}, /* 'L' */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* 'M' */
    {0x7F,0x04,0x08,0x10,0x7F}, /* 'N' */
    {0x3E,0x41,0x41,0x41,0x3E}, /* 'O' */
    {0x7F,0x09,0x09,0x09,0x06}, /* 'P' */
    {0x3E,0x41,0x51,0x21,0x5E}, /* 'Q' */
    {0x7F,0x09,0x19,0x29,0x46}, /* 'R' */
    {0x46,0x49,0x49,0x49,0x31}, /* 'S' */
    {0x01,0x01,0x7F,0x01,0x01}, /* 'T' */
    {0x3F,0x40,0x40,0x40,0x3F}, /* 'U' */
    {0x1F,0x20,0x40,0x20,0x1F}, /* 'V' */
    {0x3F,0x40,0x38,0x40,0x3F}, /* 'W' */
    {0x63,0x14,0x08,0x14,0x63}, /* 'X' */
    {0x07,0x08,0x70,0x08,0x07}, /* 'Y' */
    {0x61,0x51,0x49,0x45,0x43}, /* 'Z' */
    {0x00,0x7F,0x41,0x41,0x00}, /* '[' */
    {0x02,0x04,0x08,0x10,0x20}, /* '\' */
    {0x00,0x41,0x41,0x7F,0x00}, /* ']' */
    {0x04,0x02,0x01,0x02,0x04}, /* '^' */
    {0x40,0x40,0x40,0x40,0x40}, /* '_' */
    {0x00,0x01,0x02,0x04,0x00}, /* '`' */
    {0x20,0x54,0x54,0x54,0x78}, /* 'a' */
    {0x7F,0x48,0x44,0x44,0x38}, /* 'b' */
    {0x38,0x44,0x44,0x44,0x20}, /* 'c' */
    {0x38,0x44,0x44,0x48,0x7F}, /* 'd' */
    {0x38,0x54,0x54,0x54,0x18}, /* 'e' */
    {0x08,0x7E,0x09,0x01,0x02}, /* 'f' */
    {0x0C,0x52,0x52,0x52,0x3E}, /* 'g' */
    {0x7F,0x08,0x04,0x04,0x78}, /* 'h' */
    {0x00,0x44,0x7D,0x40,0x00}, /* 'i' */
    {0x20,0x40,0x44,0x3D,0x00}, /* 'j' */
    {0x7F,0x10,0x28,0x44,0x00}, /* 'k' */
    {0x00,0x41,0x7F,0x40,0x00}, /* 'l' */
    {0x7C,0x04,0x18,0x04,0x78}, /* 'm' */
    {0x7C,0x08,0x04,0x04,0x78}, /* 'n' */
    {0x38,0x44,0x44,0x44,0x38}, /* 'o' */
    {0x7C,0x14,0x14,0x14,0x08}, /* 'p' */
    {0x08,0x14,0x14,0x18,0x7C}, /* 'q' */
    {0x7C,0x08,0x04,0x04,0x08}, /* 'r' */
    {0x48,0x54,0x54,0x54,0x20}, /* 's' */
    {0x04,0x3F,0x44,0x40,0x20}, /* 't' */
    {0x3C,0x40,0x40,0x20,0x7C}, /* 'u' */
    {0x1C,0x20,0x40,0x20,0x1C}, /* 'v' */
    {0x3C,0x40,0x30,0x40,0x3C}, /* 'w' */
    {0x44,0x28,0x10,0x28,0x44}, /* 'x' */
    {0x0C,0x50,0x50,0x50,0x3C}, /* 'y' */
    {0x44,0x64,0x54,0x4C,0x44}, /* 'z' */
    {0x00,0x08,0x36,0x41,0x00}, /* '{' */
    {0x00,0x00,0x7F,0x00,0x00}, /* '|' */
    {0x00,0x41,0x36,0x08,0x00}, /* '}' */
    {0x10,0x08,0x08,0x10,0x08}, /* '~' */
};

int gfx_measure_text(const char *str, int scale)
{
    if (!str || scale <= 0) return 0;
    int n = (int)strlen(str);
    return n > 0 ? (n * 6 - 1) * scale : 0;
}

void gfx_draw_text(int x, int y, const char *str, int scale, uint16_t color)
{
    gfx_draw_text_clipped(x, y, 0, LCD_WIDTH, str, scale, color);
}

void gfx_draw_text_center(int y, const char *str, int scale, uint16_t color)
{
    int w = gfx_measure_text(str, scale);
    gfx_draw_text((LCD_WIDTH - w) / 2, y, str, scale, color);
}

void gfx_draw_text_clipped(int x, int y, int clip_x0, int clip_x1, const char *str, int scale, uint16_t color)
{
    if (!str || scale <= 0) return;
    int cx = x;
    while (*str) {
        unsigned char ch = (unsigned char)*str++;
        if (ch < 0x20 || ch > 0x7E) ch = '?';
        int glyph_w = 5 * scale;
        if (cx + glyph_w > clip_x0 && cx < clip_x1) {
            const uint8_t *glyph = FONT5X7[ch - 0x20];
            for (int col = 0; col < 5; col++) {
                int px0 = cx + col * scale;
                int px1 = px0 + scale;
                if (px1 <= clip_x0 || px0 >= clip_x1) continue;
                int dx0 = px0 < clip_x0 ? clip_x0 : px0;
                int dx1 = px1 > clip_x1 ? clip_x1 : px1;
                uint8_t bits = glyph[col];
                for (int row = 0; row < 7; row++) {
                    if (bits & (1U << row)) {
                        gfx_fill_rect(dx0, y + row * scale, dx1 - dx0, scale, color);
                    }
                }
            }
        }
        cx += 6 * scale;
    }
}

int gfx_measure_text_md(const char *str)
{
    if (!str) return 0;
    int n = (int)strlen(str);
    return n > 0 ? n * FONT_MD_ADV - 1 : 0;
}

void gfx_draw_text_md_clipped(int x, int y, int clip_x0, int clip_x1, const char *str, uint16_t color)
{
    uint16_t *fb = fb_ptr();
    if (!fb || !str) return;
    int x0 = clip_x0 < 0 ? 0 : clip_x0;
    int x1 = clip_x1 > LCD_WIDTH ? LCD_WIDTH : clip_x1;
    if (x0 >= x1) return;

    int cx = x;
    while (*str) {
        unsigned char ch = (unsigned char)*str++;
        if (ch < 0x20 || ch > 0x7E) ch = '?';
        if (cx + FONT_MD_W > x0 && cx < x1) {
            const uint8_t *rows = FONT_MD[ch - 0x20];
            for (int r = 0; r < FONT_MD_H; r++) {
                int dy = y + r;
                if (dy < 0 || dy >= LCD_HEIGHT) continue;
                uint8_t bits = rows[r];
                if (!bits) continue;
                uint16_t *dst_row = fb + dy * LCD_WIDTH;
                for (int c = 0; c < FONT_MD_W; c++) {
                    int dx = cx + c;
                    if (dx >= x0 && dx < x1 && (bits & (0x80U >> c))) {
                        dst_row[dx] = color;
                    }
                }
            }
        }
        cx += FONT_MD_ADV;
    }
}

void gfx_draw_mono1_clipped(int x, int y, int clip_x0, int clip_x1, const uint8_t *bits, int w, int h, uint16_t color)
{
    uint16_t *fb = fb_ptr();
    if (!fb || !bits || w <= 0 || h <= 0) return;
    int x0 = clip_x0 < 0 ? 0 : clip_x0;
    int x1 = clip_x1 > LCD_WIDTH ? LCD_WIDTH : clip_x1;
    if (x0 >= x1) return;

    int stride = (w + 7) / 8;
    for (int row = 0; row < h; row++) {
        int dy = y + row;
        if (dy < 0 || dy >= LCD_HEIGHT) continue;
        uint16_t *dst_row = fb + dy * LCD_WIDTH;
        const uint8_t *src_row = bits + row * stride;

        int c_start = x0 - x;
        int c_end   = x1 - x;
        if (c_start < 0) c_start = 0;
        if (c_end > w)   c_end = w;
        for (int col = c_start; col < c_end; col++) {
            if (src_row[col >> 3] & (0x80U >> (col & 7))) {
                dst_row[x + col] = color;
            }
        }
    }
}

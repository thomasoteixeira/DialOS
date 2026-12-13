/* Minimal drawing into the PSRAM framebuffer (RGB565, big-endian for the panel). */
#include <string.h>

#include "diag.h"
#include "font_12x22.h"

static inline uint16_t swap(uint16_t c)
{
    return (uint16_t)((c >> 8) | (c << 8));
}

void gfx_clear(uint16_t color)
{
    uint16_t *fb = lcd_fb();
    uint16_t v = swap(color);
    for (int i = 0; i < LCD_W * LCD_H; i++) {
        fb[i] = v;
    }
}

void gfx_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    uint16_t *fb = lcd_fb();
    uint16_t v = swap(color);
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    for (int j = 0; j < h; j++) {
        uint16_t *row = &fb[(y + j) * LCD_W + x];
        for (int i = 0; i < w; i++) {
            row[i] = v;
        }
    }
}

int gfx_text_width(const char *s, int scale)
{
    return (int)strlen(s) * FONT_W * scale;
}

void gfx_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale)
{
    uint16_t *fb = lcd_fb();
    uint16_t f = swap(fg), b = swap(bg);
    for (; *s; s++, x += FONT_W * scale) {
        int c = (unsigned char)*s;
        if (c < FONT_FIRST || c > FONT_LAST) c = '?';
        const uint8_t *g = font_bitmap[c - FONT_FIRST];
        for (int gy = 0; gy < FONT_H; gy++) {
            uint16_t bits = (uint16_t)((g[gy * FONT_BPR] << 8) | g[gy * FONT_BPR + 1]);
            for (int gx = 0; gx < FONT_W; gx++) {
                uint16_t v = (bits & (0x8000 >> gx)) ? f : b;
                for (int sy = 0; sy < scale; sy++) {
                    int py = y + gy * scale + sy;
                    if (py < 0 || py >= LCD_H) continue;
                    for (int sx = 0; sx < scale; sx++) {
                        int px = x + gx * scale + sx;
                        if (px >= 0 && px < LCD_W) fb[py * LCD_W + px] = v;
                    }
                }
            }
        }
    }
}

void gfx_text_center(int y, const char *s, uint16_t fg, uint16_t bg, int scale)
{
    gfx_text((LCD_W - gfx_text_width(s, scale)) / 2, y, s, fg, bg, scale);
}

void gfx_dot(int cx, int cy, int r, uint16_t color)
{
    uint16_t *fb = lcd_fb();
    uint16_t v = swap(color);
    for (int y = -r; y <= r; y++) {
        for (int x = -r; x <= r; x++) {
            int px = cx + x, py = cy + y;
            if (x * x + y * y <= r * r && px >= 0 && py >= 0 && px < LCD_W && py < LCD_H) {
                fb[py * LCD_W + px] = v;
            }
        }
    }
}

void gfx_ring(int cx, int cy, int r_in, int r_out, uint16_t color)
{
    uint16_t *fb = lcd_fb();
    uint16_t v = swap(color);
    for (int y = -r_out; y <= r_out; y++) {
        for (int x = -r_out; x <= r_out; x++) {
            int d = x * x + y * y, px = cx + x, py = cy + y;
            if (d <= r_out * r_out && d >= r_in * r_in && px >= 0 && py >= 0 && px < LCD_W &&
                py < LCD_H) {
                fb[py * LCD_W + px] = v;
            }
        }
    }
}

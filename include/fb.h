#ifndef FB_H
#define FB_H

#include <stdint.h>
#include <stdbool.h>

extern bool g_fb_ready;

void fb_set_rgb_order(bool red_first);
void fb_init(uint64_t addr, uint32_t width, uint32_t height,
             uint32_t pitch, uint8_t bpp);
int  bochs_vbe_init_fb(void);
void fb_clear(uint32_t color);
void fb_putpixel(int x, int y, uint32_t color);
void fb_draw_color_bars(void);
bool fb_is_ready(void);
uint32_t fb_get_width(void);
uint32_t fb_get_height(void);
uint32_t fb_get_pitch(void);
uint8_t *fb_get_base(void);
uint32_t fb_native_color(uint32_t color);

#endif

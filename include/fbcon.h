#ifndef FBCON_H
#define FBCON_H

#include <stdint.h>
#include <stdbool.h>

/* Framebuffer text console. Mirrors the vga_* text API but renders
 * glyphs into the linear framebuffer instead of the VGA text buffer.
 * All coordinates/sizes are in pixels; the font is 8x8. */

#define FBCON_FONT_W 8
#define FBCON_FONT_H 8

void fbcon_init(void);
void fbcon_clear(void);
void fbcon_putc(char c);
void fbcon_puts(const char *s);
void fbcon_write(const char *s, uint32_t length);
/* Graphics writers relinquish the text shadow until the next clear. */
void fbcon_invalidate(void);
void fbcon_set_color(uint8_t fg, uint8_t bg);
void fbcon_reset_color(void);
void fbcon_print_hex(uint32_t val);
int fbcon_move_cursor(unsigned col, unsigned row);
void fbcon_update_cursor(void);
/* Show the software underline only while a text reader waits for input. */
void fbcon_set_cursor_visible(bool visible);

/* 8x8 bitmap font for printable ASCII 0x20 .. 0x7E */
extern const uint8_t g_font[95][8];

#endif

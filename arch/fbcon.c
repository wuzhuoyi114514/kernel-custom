#include "fbcon.h"
#include "fb.h"
#include "terminal.h"
#include "vga.h"      /* 16-color constants */
#include <string.h>

/* ------------------------------------------------------------------
 * 8x8 bitmap font for printable ASCII 0x20 .. 0x7E.
 * Each glyph is 8 bytes; bit7 = leftmost pixel.
 * ------------------------------------------------------------------ */
const uint8_t g_font[95][8] = {
  /* 0x20 space */   {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
  /* 0x21 ! */       {0x18,0x18,0x18,0x18,0x00,0x00,0x18,0x00},
  /* 0x22 " */       {0x36,0x36,0x00,0x00,0x00,0x00,0x00,0x00},
  /* 0x23 # */       {0x36,0x36,0x7F,0x36,0x7F,0x36,0x36,0x00},
  /* 0x24 $ */       {0x0C,0x3E,0x63,0x3C,0x1C,0x63,0x3E,0x0C},
  /* 0x25 % */       {0x63,0x33,0x18,0x0C,0x06,0x33,0x63,0x00},
  /* 0x26 & */       {0x1C,0x36,0x1C,0x3B,0x66,0x66,0x3B,0x00},
  /* 0x27 ' */       {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00},
  /* 0x28 ( */       {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00},
  /* 0x29 ) */       {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00},
  /* 0x2A * */       {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00},
  /* 0x2B + */       {0x18,0x18,0x18,0x7E,0x18,0x18,0x18,0x00},
  /* 0x2C , */       {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30},
  /* 0x2D - */       {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00},
  /* 0x2E . */       {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00},
  /* 0x2F / */       {0x03,0x06,0x0C,0x18,0x30,0x60,0x40,0x00},
  /* 0x30 0 */       {0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00},
  /* 0x31 1 */       {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00},
  /* 0x32 2 */       {0x3C,0x66,0x06,0x1C,0x30,0x66,0x7E,0x00},
  /* 0x33 3 */       {0x7E,0x0C,0x18,0x0C,0x06,0x66,0x3C,0x00},
  /* 0x34 4 */       {0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,0x00},
  /* 0x35 5 */       {0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00},
  /* 0x36 6 */       {0x1C,0x30,0x60,0x7C,0x66,0x66,0x3C,0x00},
  /* 0x37 7 */       {0x7E,0x06,0x0C,0x18,0x18,0x18,0x18,0x00},
  /* 0x38 8 */       {0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00},
  /* 0x39 9 */       {0x3C,0x66,0x66,0x3E,0x0C,0x18,0x38,0x00},
  /* 0x3A : */       {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00},
  /* 0x3B ; */       {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x30},
  /* 0x3C < */       {0x06,0x0C,0x18,0x30,0x18,0x0C,0x06,0x00},
  /* 0x3D = */       {0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00},
  /* 0x3E > */       {0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x00},
  /* 0x3F ? */       {0x3C,0x66,0x0C,0x18,0x18,0x00,0x18,0x00},
  /* 0x40 @ */       {0x3C,0x66,0x6E,0x6E,0x60,0x60,0x3C,0x00},
  /* 0x41 A */       {0x3C,0x66,0x66,0x7E,0x66,0x66,0x66,0x00},
  /* 0x42 B */       {0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00},
  /* 0x43 C */       {0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00},
  /* 0x44 D */       {0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00},
  /* 0x45 E */       {0x7E,0x60,0x60,0x78,0x60,0x60,0x7E,0x00},
  /* 0x46 F */       {0x7E,0x60,0x60,0x78,0x60,0x60,0x60,0x00},
  /* 0x47 G */       {0x3C,0x66,0x60,0x6E,0x66,0x66,0x3C,0x00},
  /* 0x48 H */       {0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00},
  /* 0x49 I */       {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00},
  /* 0x4A J */       {0x1E,0x0C,0x0C,0x0C,0x0C,0x6C,0x38,0x00},
  /* 0x4B K */       {0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00},
  /* 0x4C L */       {0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00},
  /* 0x4D M */       {0x63,0x77,0x7F,0x6B,0x63,0x63,0x63,0x00},
  /* 0x4E N */       {0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00},
  /* 0x4F O */       {0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00},
  /* 0x50 P */       {0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00},
  /* 0x51 Q */       {0x3C,0x66,0x66,0x66,0x6E,0x6C,0x36,0x00},
  /* 0x52 R */       {0x7C,0x66,0x66,0x7C,0x68,0x6C,0x66,0x00},
  /* 0x53 S */       {0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00},
  /* 0x54 T */       {0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00},
  /* 0x55 U */       {0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00},
  /* 0x56 V */       {0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00},
  /* 0x57 W */       {0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00},
  /* 0x58 X */       {0x66,0x66,0x3C,0x18,0x3C,0x66,0x66,0x00},
  /* 0x59 Y */       {0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x00},
  /* 0x5A Z */       {0x7E,0x06,0x0C,0x18,0x30,0x60,0x7E,0x00},
  /* 0x5B [ */       {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00},
  /* 0x5C \ */       {0x40,0x60,0x30,0x18,0x0C,0x06,0x03,0x00},
  /* 0x5D ] */       {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00},
  /* 0x5E ^ */       {0x18,0x3C,0x66,0x00,0x00,0x00,0x00,0x00},
  /* 0x5F _ */       {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF},
  /* 0x60 ` */       {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00},
  /* 0x61 a */       {0x00,0x00,0x3C,0x06,0x3E,0x66,0x3E,0x00},
  /* 0x62 b */       {0x60,0x60,0x7C,0x66,0x66,0x66,0x7C,0x00},
  /* 0x63 c */       {0x00,0x00,0x3C,0x60,0x60,0x66,0x3C,0x00},
  /* 0x64 d */       {0x06,0x06,0x3E,0x66,0x66,0x66,0x3E,0x00},
  /* 0x65 e */       {0x00,0x00,0x3C,0x66,0x7E,0x60,0x3C,0x00},
  /* 0x66 f */       {0x1C,0x30,0x30,0x7C,0x30,0x30,0x30,0x00},
  /* 0x67 g */       {0x00,0x3E,0x66,0x66,0x3E,0x06,0x3C,0x00},
  /* 0x68 h */       {0x60,0x60,0x7C,0x66,0x66,0x66,0x66,0x00},
  /* 0x69 i */       {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00},
  /* 0x6A j */       {0x0C,0x00,0x1C,0x0C,0x0C,0x6C,0x3C,0x00},
  /* 0x6B k */       {0x60,0x60,0x66,0x6C,0x78,0x6C,0x66,0x00},
  /* 0x6C l */       {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00},
  /* 0x6D m */       {0x00,0x00,0x76,0x7F,0x6B,0x63,0x63,0x00},
  /* 0x6E n */       {0x00,0x00,0x7C,0x66,0x66,0x66,0x66,0x00},
  /* 0x6F o */       {0x00,0x00,0x3C,0x66,0x66,0x66,0x3C,0x00},
  /* 0x70 p */       {0x00,0x7C,0x66,0x66,0x7C,0x60,0x60,0x00},
  /* 0x71 q */       {0x00,0x3E,0x66,0x66,0x3E,0x06,0x06,0x00},
  /* 0x72 r */       {0x00,0x00,0x6C,0x76,0x60,0x60,0x60,0x00},
  /* 0x73 s */       {0x00,0x00,0x3C,0x70,0x1C,0x66,0x3C,0x00},
  /* 0x74 t */       {0x30,0x30,0x7C,0x30,0x30,0x30,0x1C,0x00},
  /* 0x75 u */       {0x00,0x00,0x66,0x66,0x66,0x66,0x3E,0x00},
  /* 0x76 v */       {0x00,0x00,0x66,0x66,0x66,0x3C,0x18,0x00},
  /* 0x77 w */       {0x00,0x00,0x63,0x63,0x6B,0x7F,0x36,0x00},
  /* 0x78 x */       {0x00,0x00,0x66,0x3C,0x18,0x3C,0x66,0x00},
  /* 0x79 y */       {0x00,0x00,0x66,0x66,0x66,0x3E,0x06,0x3C},
  /* 0x7A z */       {0x00,0x00,0x7E,0x0C,0x18,0x30,0x7E,0x00},
  /* 0x7B { */       {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00},
  /* 0x7C | */       {0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x00},
  /* 0x7D } */       {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00},
  /* 0x7E ~ */       {0x3C,0x66,0x0C,0x18,0x30,0x66,0x3C,0x00},
};

/* Map VGA 16-color index to 32-bit RGB (Bochs VBE = xRGB, little-endian mem) */
static const uint32_t g_vga_rgb[16] = {
  0x00000000, /* 0 black   */
  0x000000AA, /* 1 blue    */
  0x0000AA00, /* 2 green   */
  0x0000AAAA, /* 3 cyan    */
  0x00AA0000, /* 4 red     */
  0x00AA00AA, /* 5 magenta */
  0x00AA5500, /* 6 brown   */
  0x00AAAAAA, /* 7 gray    */
  0x00555555, /* 8 dkgray  */
  0x000000FF, /* 9 lt blue */
  0x0000FF00, /*10 lt green*/
  0x0000FFFF, /*11 lt cyan */
  0x00FF0000, /*12 lt red  */
  0x00FF00FF, /*13 lt mag  */
  0x00FFFF00, /*14 yellow  */
  0x00FFFFFF, /*15 white   */
};

static struct terminal vt;
static int g_col = 0;
static int g_row = 0;
static uint8_t g_fg = COLOR_WHITE;
static uint8_t g_bg = COLOR_BLACK;
/* The input reader owns visibility. Keeping the caret hidden between reads
 * lets desktop/framebuffer programs draw without a text cursor overlay. Save
 * native framebuffer pixels so moving over an existing glyph is lossless,
 * including on GOP framebuffers with RGB byte order. */
#define CURSOR_HEIGHT 2
static bool g_cursor_visible;
static bool g_cursor_drawn;
static int g_cursor_x, g_cursor_y;
static uint32_t g_cursor_pixels[CURSOR_HEIGHT][FBCON_FONT_W];

/* Text state lives in ordinary RAM, including during early boot before the
 * allocator exists. A ring rotates rows without reading slow device memory.
 * The second grid remembers what is already displayed, so scrolling repeated
 * or blank cells does not rewrite the whole framebuffer. Larger modes retain
 * the direct pixel path. This covers text modes through 4096 x 2048. */
#define TEXT_MAX_COLS 512
#define TEXT_MAX_ROWS 256
static uint16_t g_cells[TEXT_MAX_ROWS][TEXT_MAX_COLS];
static uint16_t g_displayed[TEXT_MAX_ROWS][TEXT_MAX_COLS];
static uint8_t g_edge[TEXT_MAX_ROWS], g_displayed_edge[TEXT_MAX_ROWS];
static unsigned g_top;
static bool g_shadow, g_dirty;
static unsigned g_dirty_left, g_dirty_right, g_dirty_top, g_dirty_bottom;
static void fbcon_hide_cursor(void);

static void mark_dirty(unsigned left, unsigned top, unsigned right, unsigned bottom) {
    if (!g_dirty) {
        g_dirty_left = left; g_dirty_right = right;
        g_dirty_top = top; g_dirty_bottom = bottom;
    } else {
        if (left < g_dirty_left) g_dirty_left = left;
        if (right > g_dirty_right) g_dirty_right = right;
        if (top < g_dirty_top) g_dirty_top = top;
        if (bottom > g_dirty_bottom) g_dirty_bottom = bottom;
    }
    g_dirty = true;
}

void fbcon_invalidate(void) {
    fbcon_hide_cursor();
    g_shadow = false;
    g_dirty = false;
}

static int fbcon_cols(void) {
    return g_fb_ready ? (int)(fb_get_width() / FBCON_FONT_W) : 80;
}
static int fbcon_rows(void) {
    return g_fb_ready ? (int)(fb_get_height() / FBCON_FONT_H) : 25;
}

static void fbcon_hide_cursor(void) {
    if (!g_cursor_drawn) return;
    uint8_t *base = fb_get_base();
    uint32_t pitch = fb_get_pitch();
    for (int y = 0; y < CURSOR_HEIGHT; y++) {
        uint32_t *row = (uint32_t *)(base + (g_cursor_y + y) * pitch);
        for (int x = 0; x < FBCON_FONT_W; x++)
            row[g_cursor_x + x] = g_cursor_pixels[y][x];
    }
    g_cursor_drawn = false;
}

/* Draw one glyph cell at (col,row) */
static void fbcon_render_cell(int col, int row, uint16_t cell) {
    if (!g_fb_ready) return;
    uint32_t fg = fb_native_color(g_vga_rgb[(cell >> 8) & 0xF]);
    uint32_t bg = fb_native_color(g_vga_rgb[cell >> 12]);
    char c = (char)(cell & 255u);
    int px0 = col * FBCON_FONT_W;
    int py0 = row * FBCON_FONT_H;
    const uint8_t *glyph = (c >= 0x20 && c <= 0x7E) ? g_font[c - 0x20]
                                                       : g_font['?' - 0x20];

    for (int y = 0; y < FBCON_FONT_H; y++) {
        uint8_t line = glyph[y];
        volatile uint32_t *pixels = (volatile uint32_t *)(fb_get_base() +
                                    (py0 + y) * fb_get_pitch()) + px0;
        for (int x = 0; x < FBCON_FONT_W; x++) {
            pixels[x] = (line & (0x80 >> x)) ? fg : bg;
        }
    }
}

static uint16_t make_cell(char c) {
    return (uint8_t)c | ((uint16_t)(g_fg & 15u) << 8) |
           ((uint16_t)(g_bg & 15u) << 12);
}

static void fbcon_store(int col, int row, uint16_t cell) {
    if (g_shadow) {
        g_cells[(g_top + (unsigned)row) % (unsigned)fbcon_rows()][col] = cell;
        mark_dirty((unsigned)col, (unsigned)row, (unsigned)col + 1u, (unsigned)row + 1u);
    } else {
        fbcon_render_cell(col, row, cell);
    }
}

static void fbcon_draw_cell(int col, int row, char c) {
    fbcon_store(col, row, make_cell(c));
}

static void fill_rows(int start, int height, uint32_t left, uint32_t right, uint8_t bg) {
    uint32_t color = fb_native_color(g_vga_rgb[bg & 15u]);
    for (int y = start; y < start + height; y++) {
        volatile uint32_t *row = (volatile uint32_t *)(fb_get_base() + y * fb_get_pitch());
        for (uint32_t x = left; x < right; x++) row[x] = color;
    }
}

static void fbcon_flush(void) {
    if (!g_shadow || !g_dirty) return;
    unsigned rows = (unsigned)fbcon_rows(), cols = (unsigned)fbcon_cols();
    for (unsigned row = g_dirty_top; row < g_dirty_bottom; row++) {
        unsigned source = (g_top + row) % rows;
        for (unsigned col = g_dirty_left; col < g_dirty_right; col++) {
            uint16_t cell = g_cells[source][col];
            if (cell == g_displayed[row][col]) continue;
            fbcon_render_cell((int)col, (int)row, cell);
            g_displayed[row][col] = cell;
        }
        if (g_edge[source] != g_displayed_edge[row]) {
            fill_rows((int)row * FBCON_FONT_H, FBCON_FONT_H,
                      cols * FBCON_FONT_W, fb_get_width(), g_edge[source]);
            g_displayed_edge[row] = g_edge[source];
        }
    }
    g_dirty = false;
}

static void fbcon_scroll(void) {
    if (!g_fb_ready) return;
    int rows = fbcon_rows();
    int h = FBCON_FONT_H;
    uint8_t *base = fb_get_base();
    uint32_t pitch = fb_get_pitch();
    uint32_t width = fb_get_width();
    if (g_shadow) {
        unsigned bottom = g_top;
        g_top = (g_top + 1u) % (unsigned)rows;
        for (int col = 0; col < fbcon_cols(); col++)
            g_cells[bottom][col] = make_cell(' ');
        g_edge[bottom] = g_bg & 15u;
        mark_dirty(0, 0, (unsigned)fbcon_cols(), (unsigned)rows);
        return;
    }
    /* Move every row up by one line of glyphs */
    for (int y = 0; y < (rows - 1) * h; y++) {
        volatile uint32_t *d = (volatile uint32_t *)(base + y * pitch);
        volatile uint32_t *s = (volatile uint32_t *)(base + (y + h) * pitch);
        for (uint32_t x = 0; x < width; x++) d[x] = s[x];
    }
    /* Clear the bottom row */
    int last = (rows - 1) * h;
    fill_rows(last, h, 0, width, g_bg);
}

static void reset_terminal(void) {
    vt = (struct terminal){.fg = COLOR_WHITE, .draw = fbcon_store, .scroll = fbcon_scroll};
}

void fbcon_init(void) {
    reset_terminal();
    g_col = 0;
    g_row = 0;
    g_fg = COLOR_WHITE;
    g_bg = COLOR_BLACK;
    g_cursor_visible = false;
    g_cursor_drawn = false;
    g_shadow = g_dirty = false;
    g_top = 0;
}

void fbcon_clear(void) {
    reset_terminal();
    fbcon_hide_cursor();
    if (g_fb_ready) {
        fill_rows(0, (int)fb_get_height(), 0, fb_get_width(), g_bg);
    }
    g_top = 0;
    g_dirty = false;
    unsigned cols = (unsigned)fbcon_cols(), rows = (unsigned)fbcon_rows();
    g_shadow = g_fb_ready && cols && rows && cols <= TEXT_MAX_COLS && rows <= TEXT_MAX_ROWS;
    if (g_shadow) {
        uint16_t blank = make_cell(' ');
        for (unsigned row = 0; row < rows; row++) {
            for (unsigned col = 0; col < cols; col++)
                g_cells[row][col] = g_displayed[row][col] = blank;
            g_edge[row] = g_displayed_edge[row] = g_bg & 15u;
        }
    }
    g_col = 0;
    g_row = 0;
    fbcon_update_cursor();
}

void fbcon_set_color(uint8_t fg, uint8_t bg) {
    g_fg = fg;
    g_bg = bg;
    fbcon_update_cursor();
}

void fbcon_reset_color(void) {
    g_fg = COLOR_WHITE;
    g_bg = COLOR_BLACK;
    fbcon_update_cursor();
}

int fbcon_move_cursor(unsigned col, unsigned row) {
    if (!g_fb_ready || col >= (unsigned)fbcon_cols() || row >= (unsigned)fbcon_rows()) return -1;
    vt.wrap = false;
    g_col = col;
    g_row = row;
    fbcon_update_cursor();
    return 0;
}

void fbcon_update_cursor(void) {
    fbcon_hide_cursor();
    fbcon_flush();
    if (!g_cursor_visible || vt.hidden || !g_fb_ready ||
        fbcon_cols() == 0 || fbcon_rows() == 0) return;
    g_cursor_x = g_col * FBCON_FONT_W;
    g_cursor_y = (g_row + 1) * FBCON_FONT_H - CURSOR_HEIGHT;
    uint8_t *base = fb_get_base();
    uint32_t pitch = fb_get_pitch();
    uint32_t fg = fb_native_color(g_vga_rgb[g_fg & 0xF]);
    for (int y = 0; y < CURSOR_HEIGHT; y++) {
        uint32_t *row = (uint32_t *)(base + (g_cursor_y + y) * pitch);
        for (int x = 0; x < FBCON_FONT_W; x++) {
            g_cursor_pixels[y][x] = row[g_cursor_x + x];
            row[g_cursor_x + x] = fg;
        }
    }
    g_cursor_drawn = true;
}

void fbcon_set_cursor_visible(bool visible) {
    g_cursor_visible = visible;
    fbcon_update_cursor();
}

static void fbcon_process_char(char c) {
    if (!g_fb_ready || fbcon_cols() == 0 || fbcon_rows() == 0) return;

    if (c == '\n') {
        g_col = 0;
        g_row++;
    } else if (c == '\r') {
        g_col = 0;
    } else if (c == '\t') {
        g_col = (g_col + 8) & ~7;
    } else if (c == '\b') {
        if (g_col > 0) g_col--;
        else if (g_row > 0) { g_row--; g_col = fbcon_cols() - 1; }
        fbcon_draw_cell(g_col, g_row, ' ');
    } else if (c == 0x7F) {
        if (g_col > 0) g_col--;
        else if (g_row > 0) { g_row--; g_col = fbcon_cols() - 1; }
    } else if (c == 0x18) {
        if (g_col < fbcon_cols() - 1) g_col++;
        else { g_col = 0; g_row++; }
    } else {
        fbcon_draw_cell(g_col, g_row, c);
        g_col++;
    }

    if (g_col >= fbcon_cols()) {
        g_col = 0;
        g_row++;
    }
    if (g_row >= fbcon_rows()) {
        fbcon_scroll();
        g_row = fbcon_rows() - 1;
        g_col = 0;
    }
}

void fbcon_terminal(const char *s, uint32_t length, void (*reply)(void *, unsigned, unsigned),
                    void *owner) {
    if (!g_fb_ready || !fbcon_cols() || !fbcon_rows()) return;
    fbcon_hide_cursor();
    vt.cols = fbcon_cols();
    vt.rows = fbcon_rows();
    vt.x = g_col;
    vt.y = g_row;
    vt.reply = reply;
    vt.owner = owner;
    for (uint32_t i = 0; i < length; i++) vt_byte(&vt, s[i]);
    vt.owner = NULL;
    g_col = vt.x;
    g_row = vt.y;
    fbcon_update_cursor();
}

void fbcon_write(const char *s, uint32_t length) {
    if (!s || !length || !g_fb_ready) return;
    fbcon_hide_cursor();
    reset_terminal();
    for (uint32_t i = 0; i < length; i++) fbcon_process_char(s[i]);
    fbcon_update_cursor();
}

void fbcon_putc(char c) {
    fbcon_write(&c, 1);
}

void fbcon_puts(const char *s) {
    if (!g_fb_ready) return;
    fbcon_write(s, (uint32_t)strlen(s));
}

void fbcon_print_hex(uint32_t val) {
    if (!g_fb_ready) return;
    char hex[] = "0123456789ABCDEF";
    char buf[9];
    buf[8] = '\0';
    for (int i = 7; i >= 0; i--) {
        buf[i] = hex[val & 0xF];
        val >>= 4;
    }
    fbcon_puts("0x");
    fbcon_puts(buf);
}

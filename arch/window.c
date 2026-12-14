#include "window.h"
#include "debug.h"
#include "fbcon.h"
#include "fb.h"
#include "keyboard.h"
#include "memory.h"
#include "vga.h"
#include "mouse.h"

int wm_blit(const uint32_t *pixels, uint32_t left, uint32_t top, uint32_t width, uint32_t height) {
    if (!fb_is_ready() || left >= fb_get_width() || top >= fb_get_height() ||
        width > fb_get_width() - left || height > fb_get_height() - top ||
        fb_get_pitch() / 4 < fb_get_width()) return -1;
    fbcon_invalidate();
    bool swap = fb_native_color(0xff) != 0xff;
    for (uint32_t row = 0; row < height; row++) {
        uint32_t *dst = (uint32_t *)(fb_get_base() + (top + row) * fb_get_pitch()) + left;
        if (swap) {
            for (uint32_t col = 0; col < width; col++) dst[col] = fb_native_color(pixels[col]);
        } else {
            const uint32_t *src = pixels;
            uint32_t count = width;
            __asm__ volatile("cld; rep movsl" : "+D"(dst), "+S"(src), "+c"(count) :: "memory");
        }
        pixels += width;
    }
    return 0;
}

int wm_event(struct mouse_event *event, bool wait) {
    for (;;) {
        int key = (uint8_t)keyboard_buffer_pop();
        if (key) return key;
        if (mouse_event_pop(event) == 0) return 0;
        if (!wait) return -1;
        __asm__ volatile("sti; hlt; cli" ::: "memory");
    }
}

static struct {
    struct window windows[WM_MAX_WINDOWS];
    int count;
    int next_id;
    int focused_idx;
    bool active;
    int fb_w, fb_h;
    uint32_t *fb;
    uint32_t bg_color;
    int mouse_x, mouse_y;
    int mouse_buttons;
} wm;

int wm_init(void) {
    wm.count = 0;
    wm.next_id = 1;
    wm.focused_idx = -1;
    wm.active = false;
    wm.bg_color = 0x00333355;

    if (fb_is_ready()) {
        wm.fb_w = fb_get_width();
        wm.fb_h = fb_get_height();
        wm.fb = (uint32_t *)fb_get_base();
        return 0;
    }
    return -1;
}

bool wm_active(void) { return wm.active; }

void wm_set_fb_mode(bool on) {
    wm.active = on;
    if (on) {
        fbcon_invalidate();
        uint32_t bg = wm.bg_color;
        for (int i = 0; i < wm.fb_w * wm.fb_h; i++)
            wm.fb[i] = bg;
    }
}

static struct window *win_by_id(int id) {
    for (int i = 0; i < wm.count; i++)
        if (wm.windows[i].id == id) return &wm.windows[i];
    return NULL;
}

static int idx_by_id(int id) {
    for (int i = 0; i < wm.count; i++)
        if (wm.windows[i].id == id) return i;
    return -1;
}

static uint32_t make_color(uint8_t r, uint8_t g, uint8_t b) {
    return (uint32_t)r << 16 | (uint32_t)g << 8 | b;
}

static void draw_char(uint32_t *buf, int buf_w, int x, int y, char c, uint32_t fg, uint32_t bg) {
    if (c < 0x20 || c > 0x7E) return;
    const uint8_t *glyph = g_font[c - 0x20];
    for (int row = 0; row < FBCON_FONT_H && y + row < buf_w * 2000; row++) {
        uint8_t line = glyph[row];
        for (int col = 0; col < FBCON_FONT_W; col++) {
            int px = x + col;
            int py = y + row;
            buf[py * buf_w + px] = (line & (0x80 >> col)) ? fg : bg;
        }
    }
}

static void draw_title_bar(uint32_t *buf, int buf_w, struct window *win) {
    int w = win->width;
    uint32_t bg = win->focused ? make_color(0x00, 0x66, 0xCC) : make_color(0x55, 0x55, 0x77);
    uint32_t fg = 0x00FFFFFF;
    for (int row = 0; row < WM_TITLE_H; row++)
        for (int col = 0; col < w; col++)
            buf[row * buf_w + col] = bg;
    int tx = 4;
    for (int i = 0; win->title[i] && tx + FBCON_FONT_W < w; i++) {
        draw_char(buf, buf_w, tx, (WM_TITLE_H - FBCON_FONT_H) / 2, win->title[i], fg, bg);
        tx += FBCON_FONT_W;
    }
}

static void win_render(struct window *win) {
    int bw = win->width;
    int bh = win->height;
    uint32_t *buf = win->pixels;

    for (int i = 0; i < bw * bh; i++)
        buf[i] = 0x00FFFFFF;
    draw_title_bar(buf, bw, win);
    for (int col = 0; col < bw; col++) {
        buf[WM_TITLE_H * bw + col] = 0x00888888;
        buf[(bh - 1) * bw + col] = 0x00888888;
    }
    for (int row = 0; row < bh; row++) {
        buf[row * bw + 0] = 0x00888888;
        buf[row * bw + bw - 1] = 0x00888888;
    }
}

static void wm_composite_win(struct window *win) {
    int sx = win->x;
    int sy = win->y;
    int bw = win->width;
    int bh = win->height;
    for (int row = 0; row < bh; row++) {
        int scr_y = sy + row;
        if (scr_y < 0 || scr_y >= wm.fb_h) continue;
        for (int col = 0; col < bw; col++) {
            int scr_x = sx + col;
            if (scr_x < 0 || scr_x >= wm.fb_w) continue;
            wm.fb[scr_y * wm.fb_w + scr_x] = win->pixels[row * bw + col];
        }
    }
}

int wm_create(int x, int y, int w, int h, const char *title) {
    if (wm.count >= WM_MAX_WINDOWS) return -1;
    if (x + w > wm.fb_w || y + h > wm.fb_h) return -1;

    struct window *win = &wm.windows[wm.count];
    win->id = wm.next_id++;
    win->x = x;
    win->y = y;
    win->width = w;
    win->height = h;
    win->visible = true;
    win->focused = false;
    win->key_head = win->key_tail = 0;

    int i;
    for (i = 0; title[i] && i < 63; i++)
        win->title[i] = title[i];
    win->title[i] = '\0';

    win->pixels = (uint32_t *)kmalloc(w * h * 4);
    if (!win->pixels) return -1;

    win_render(win);
    wm.count++;
    wm_focus(win->id);
    return win->id;
}

void wm_destroy(int id) {
    int idx = idx_by_id(id);
    if (idx < 0) return;

    kfree(wm.windows[idx].pixels);
    for (int i = idx; i < wm.count - 1; i++)
        wm.windows[i] = wm.windows[i + 1];
    wm.count--;
    if (wm.focused_idx >= wm.count)
        wm.focused_idx = wm.count - 1;
    else if (wm.focused_idx == idx)
        wm_focus(wm.count > 0 ? wm.windows[0].id : -1);
}

void wm_focus(int id) {
    if (wm.focused_idx >= 0)
        wm.windows[wm.focused_idx].focused = false;
    wm.focused_idx = idx_by_id(id);
    if (wm.focused_idx >= 0) {
        wm.windows[wm.focused_idx].focused = true;
        win_render(&wm.windows[wm.focused_idx]);
    }
}

void wm_fill(int id, uint32_t color) {
    struct window *win = win_by_id(id);
    if (!win) return;
    int n = win->width * win->height;
    for (int i = 0; i < n; i++)
        win->pixels[i] = color;
}

void wm_rect(int id, int rx, int ry, int rw, int rh, uint32_t color) {
    struct window *win = win_by_id(id);
    if (!win) return;
    int bw = win->width;
    for (int row = ry; row < ry + rh && row < win->height; row++) {
        if (row < 0) continue;
        for (int col = rx; col < rx + rw && col < win->width; col++) {
            if (col < 0) continue;
            win->pixels[row * bw + col] = color;
        }
    }
}

void wm_putchar(int id, int x, int y, char c, uint32_t fg, uint32_t bg) {
    struct window *win = win_by_id(id);
    if (!win) return;
    draw_char(win->pixels, win->width, x, y, c, fg, bg);
}

void wm_puts(int id, int x, int y, const char *s, uint32_t fg, uint32_t bg) {
    struct window *win = win_by_id(id);
    if (!win) return;
    int cx = x;
    int cy = y;
    for (int i = 0; s[i]; i++) {
        if (s[i] == '\n') { cx = x; cy += FBCON_FONT_H + 2; continue; }
        if (cx + FBCON_FONT_W > win->width) { cx = x; cy += FBCON_FONT_H + 2; }
        draw_char(win->pixels, win->width, cx, cy, s[i], fg, bg);
        cx += FBCON_FONT_W;
    }
}

static void wm_draw_cursor(void) {
    int x = wm.mouse_x;
    int y = wm.mouse_y;
    if (x < 0 || x >= wm.fb_w || y < 0 || y >= wm.fb_h) return;
    static const uint8_t cursor[12][12] = {
        {1,0,0,0,0,0,0,0,0,0,0,0},
        {1,1,0,0,0,0,0,0,0,0,0,0},
        {1,2,1,0,0,0,0,0,0,0,0,0},
        {1,2,2,1,0,0,0,0,0,0,0,0},
        {1,2,2,2,1,0,0,0,0,0,0,0},
        {1,2,2,2,2,1,0,0,0,0,0,0},
        {1,2,2,2,2,2,1,0,0,0,0,0},
        {1,2,2,2,2,2,2,1,0,0,0,0},
        {1,2,2,2,2,2,2,2,1,0,0,0},
        {1,2,2,2,2,2,2,2,2,1,0,0},
        {1,2,2,2,1,1,0,0,0,0,0,0},
        {1,2,2,1,0,0,0,0,0,0,0,0},
    };
    for (int row = 0; row < 12 && y + row < wm.fb_h; row++) {
        for (int col = 0; col < 12 && x + col < wm.fb_w; col++) {
            uint8_t p = cursor[row][col];
            if (p == 0) continue;
            wm.fb[(y + row) * wm.fb_w + (x + col)] = (p == 1) ? 0x00000000 : 0x00FFFFFF;
        }
    }
}

void wm_composite(void) {
    if (!wm.active) return;
    fbcon_invalidate();
    uint32_t bg = wm.bg_color;
    for (int i = 0; i < wm.fb_w * wm.fb_h; i++)
        wm.fb[i] = bg;
    for (int i = 0; i < wm.count; i++) {
        if (wm.windows[i].visible)
            wm_composite_win(&wm.windows[i]);
    }
    wm_draw_cursor();
}

void wm_handle_mouse(struct mouse_event *ev) {
    int old_buttons = wm.mouse_buttons;
    wm.mouse_x += ev->dx;
    wm.mouse_y += ev->dy;
    if (wm.mouse_x < 0) wm.mouse_x = 0;
    if (wm.mouse_y < 0) wm.mouse_y = 0;
    if (wm.mouse_x >= wm.fb_w) wm.mouse_x = wm.fb_w - 1;
    if (wm.mouse_y >= wm.fb_h) wm.mouse_y = wm.fb_h - 1;
    wm.mouse_buttons = ev->buttons;

    if ((ev->buttons & 1) && !(old_buttons & 1)) {
        for (int i = wm.count - 1; i >= 0; i--) {
            struct window *win = &wm.windows[i];
            if (wm.mouse_x >= win->x && wm.mouse_x < win->x + win->width &&
                wm.mouse_y >= win->y && wm.mouse_y < win->y + win->height) {
                wm_focus(win->id);
                break;
            }
        }
    }
}

int wm_read_key(int id) {
    struct window *win = win_by_id(id);
    if (!win) return -1;

    for (;;) {
        struct mouse_event mev;
        int mouse_updated = 0;
        while (mouse_event_pop(&mev) == 0) {
            wm_handle_mouse(&mev);
            mouse_updated = 1;
        }
        if (mouse_updated)
            wm_composite();
        __asm__ __volatile__("cli");
        char c = keyboard_buffer_pop();
        if (c != 0) {
            __asm__ __volatile__("sti");
            if (id == (wm.focused_idx >= 0 ? wm.windows[wm.focused_idx].id : -1))
                return (unsigned char)c;
            continue;
        }
        __asm__ __volatile__("sti; hlt");
    }
}

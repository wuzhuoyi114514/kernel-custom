#ifndef WINDOW_H
#define WINDOW_H

#include <stdint.h>
#include <stdbool.h>

struct mouse_event;

#define WM_MAX_WINDOWS  8
#define WM_TITLE_H      14
#define WM_BORDER       1
#define WM_KEY_QUEUE    16

struct window {
    int id;
    int x, y;
    int width, height;
    char title[64];
    uint32_t *pixels;
    bool visible;
    bool focused;
    char key_queue[WM_KEY_QUEUE];
    int key_head, key_tail;
};

int  wm_init(void);
int  wm_blit(const uint32_t *pixels, uint32_t left, uint32_t top, uint32_t width, uint32_t height);
int  wm_event(struct mouse_event *event, bool wait);
int  wm_create(int x, int y, int w, int h, const char *title);
void wm_destroy(int id);
void wm_focus(int id);
void wm_fill(int id, uint32_t color);
void wm_rect(int id, int rx, int ry, int rw, int rh, uint32_t color);
void wm_putchar(int id, int x, int y, char c, uint32_t fg, uint32_t bg);
void wm_puts(int id, int x, int y, const char *s, uint32_t fg, uint32_t bg);
void wm_composite(void);
int  wm_read_key(int id);
void wm_handle_mouse(struct mouse_event *ev);
void wm_set_fb_mode(bool on);
bool wm_active(void);

#endif

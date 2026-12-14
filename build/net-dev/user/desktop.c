#include "syscall.h"

#define NULL ((void*)0)

static void print(const char *s) {
    int len = 0;
    while (s[len]) len++;
    sys_write(1, s, len);
}

static void println(const char *s) {
    print(s);
    print("\n");
}

static int wids[4];
static int win_count = 0;
static int focus_idx = 0;

static void draw_win0(int wid) {
    sys_wm_fill(wid, 0x00FFFFFF);
    struct wm_rect_args r = {wid, 0, 14, 180, 18, 0x00003366};
    sys_wm_rect(&r);
    struct wm_puts_args p = {wid, 6, 16, "Antigravity OS", 0x00FFFFFF, 0x00003366};
    sys_wm_puts(&p);
    p.x = 6; p.y = 40; p.text = "Tab: switch"; p.fg = 0; p.bg = 0x00FFFFFF;
    sys_wm_puts(&p);
    p.x = 6; p.y = 54; p.text = "Q:   quit"; p.fg = 0; p.bg = 0x00FFFFFF;
    sys_wm_puts(&p);
}

static void draw_win1(int wid) {
    sys_wm_fill(wid, 0x00FFFFCC);
    int cols[] = {0x00FF0000, 0x0000FF00, 0x000000FF, 0x00FFFF00, 0x00FF00FF, 0x0000FFFF};
    for (int i = 0; i < 6; i++) {
        struct wm_rect_args r = {wid, 6 + (i % 3) * 56, 20 + (i / 3) * 32, 48, 24, cols[i]};
        sys_wm_rect(&r);
    }
    struct wm_puts_args p = {wid, 6, 90, "Colors", 0, 0x00FFFFCC};
    sys_wm_puts(&p);
}

static void draw_win2(int wid) {
    sys_wm_fill(wid, 0x00E8E8E8);
    struct wm_puts_args p = {wid, 6, 20, "Hello from Window 3!", 0x00000088, 0x00E8E8E8};
    sys_wm_puts(&p);
    p.y = 40; p.text = "Simple window system"; p.fg = 0x00880000;
    sys_wm_puts(&p);
}

void _start(void) {
    wids[0] = sys_wm_create(&(struct wm_create_args){20, 20, 180, 100, "Welcome"});
    if (wids[0] < 0) {
        println("wm: framebuffer not available");
        sys_exit(1);
    }
    wids[1] = sys_wm_create(&(struct wm_create_args){60, 45, 176, 110, "Graphics"});
    wids[2] = sys_wm_create(&(struct wm_create_args){100, 70, 170, 80, "About"});

    for (int i = 0; i < 3; i++)
        if (wids[i] >= 0) win_count++;
    if (win_count == 0) {
        println("wm: no windows created");
        sys_exit(1);
    }

    draw_win0(wids[0]);
    draw_win1(wids[1]);
    if (win_count > 2) draw_win2(wids[2]);

    sys_wm_refresh();

    for (;;) {
        int key = sys_wm_readkey(wids[focus_idx]);
        if (key < 0) break;
        if (key == 'q' || key == 'Q') break;
        if (key == '\t')
            focus_idx = (focus_idx + 1) % win_count;
    }

    for (int i = 0; i < win_count; i++)
        sys_wm_destroy(wids[i]);
    sys_wm_refresh();
    sys_exit(0);
}

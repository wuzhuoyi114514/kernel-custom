/* Antigravity's two-client Wayland demo, using the GOP blit backend. */
#include "wayland_server.h"
#include "desktop_draw.h"
#include <sys/wait.h>

#define CLIENTS 2
#define BAR 28
static struct client clients[CLIENTS];
static int listener, focus, mx, my, buttons, dragging, children[CLIENTS];
static bool redraw;

static void draw_window(struct client *c, bool active) {
    if (!c->mapped) return;
    int x = c->x, y = c->y, w = c->width, h = c->height;
    panel(x + 4, y + 7, w + 6, h + BAR + 4, 0x17192f);
    panel(x - 2, y - 2, w + 4, h + BAR + 4, active ? 0x74eddb : 0x8889aa);
    panel(x, y, w, h + BAR, active ? 0x253853 : 0x353650);
    text(x + 12, y + 10, c->title, 1, 0xf6f6ff);
    fill(x + w - 21, y + 10, 8, 8, active ? 0x74eddb : 0x8889aa);
    y += BAR;
    for (int row = clamp(top - y, 0, h); row < h && y + row < bottom; row++) {
        for (int col = clamp(left - x, 0, w); col < w && x + col < right; col++) {
            uint32_t src = c->image[row * w + col];
            uint32_t *dst = &pixels[(row + y - top) * (right - left) + col + x - left];
            unsigned alpha = src >> 24;
            if (alpha == 255) *dst = src & 0xffffff;
            else if (alpha) {
                unsigned rgb = 0;
                for (int shift = 0; shift <= 16; shift += 8) {
                    unsigned value = ((src >> shift) & 255) + (((*dst >> shift) & 255) * (255-alpha) + 127) / 255;
                    rgb |= (value > 255 ? 255 : value) << shift;
                }
                *dst = rgb;
            }
        }
    }
}

/* The raster helpers clip to the current strip, keeping the compositor
 * below the loader's 1 MiB limit regardless of the GOP resolution. */
static bool render(int x, int y, int w, int h) {
    left = x;
    right = clamp(x + w, 0, screen.width);
    int end = clamp(y + h, 0, screen.height);
    if (left >= right) return true;
    int rows = (sizeof(pixels) / sizeof(*pixels)) / (right - left);
    for (top = y; top < end; top = bottom) {
        bottom = clamp(top + rows, top, end);
        wallpaper();
        fill(0, 0, screen.width, 36, 0x14182d);
        text(18, 14, "ANTIGRAVITY   /   WAYLAND", 1, 0x74eddb);
        text(screen.width-218, 14, "wl_shm    +    xdg-shell", 1, 0xdddaf1);
        center(screen.width/2, screen.height-28, "TAB  Focus     Arrows / drag  Move     Q  Quit", 1, 0xffffff);
        draw_window(&clients[1-focus], false);
        draw_window(&clients[focus], true);
        for (int i = 0; i < 14; i++) {
            fill(mx, my+i, i*2/3+2, 1, 0x11152b);
            if (i >= 3 && i < 12) fill(mx+1, my+i, i*2/3-1, 1, 0xffffff);
        }
        if (sys_wm_blit(pixels, left, top, right-left, bottom-top)) return false;
    }
    return true;
}

static void move(struct client *c, int dx, int dy) {
    c->x = clamp(c->x + dx, 2, screen.width - c->width - 2);
    c->y = clamp(c->y + dy, 40, screen.height - c->height - BAR - 40);
    redraw = true;
}

static bool handle_input(void) {
    struct mouse_event mouse;
    for (int i = 0; i < 32; i++) {
        int key = sys_wm_event(&mouse, 0);
        if (key < 0) break;
        if (key == 'q' || key == 'Q' || key == 3 || key == 27) return false;
        if (key == '\t' && clients[1-focus].mapped) {
            focus = 1-focus;
            redraw = true;
        } else if (key >= 0x11 && key <= 0x14 && clients[focus].mapped) {
            move(&clients[focus], (key == 0x14) * 16 - (key == 0x13) * 16,
                                  (key == 0x12) * 16 - (key == 0x11) * 16);
        } else if (!key) {
            int old_x = mx, old_y = my;
            mx = clamp(mx + mouse.dx, 0, screen.width-1);
            my = clamp(my + mouse.dy, 0, screen.height-1);
            if (!(mouse.buttons & 1)) dragging = false;
            else if (!(buttons & 1)) {
                for (int j = 0; j < CLIENTS; j++) {
                    int idx = j ? 1-focus : focus;
                    struct client *c = &clients[idx];
                    if (c->mapped && mx >= c->x && mx < c->x+c->width &&
                        my >= c->y && my < c->y+c->height+BAR) {
                        focus = idx;
                        dragging = my < c->y + BAR;
                        break;
                    }
                }
            } else if (dragging) move(&clients[focus], mx-old_x, my-old_y);
            buttons = mouse.buttons;
            redraw = true;
        }
    }
    return true;
}

static int launch(int index) {
    int pid = sys_fork();
    if (pid) return pid;
    sys_close(listener);
    char *args[] = {"/wayland_client.elf", index ? "horizon" : "spectrum", NULL};
    sys_execve(args[0], args, NULL);
    sys_exit(1);
    return -1;
}

static void disconnect_client(struct client *c) {
    if (c->input.fd < 0) return;
    sys_close(c->input.fd);
    release_pool(c);
    c->input.fd = -1;
    c->mapped = false;
    redraw = true;
}

static bool present(void) {
    if (redraw && !render(0, 0, screen.width, screen.height)) return false;
    for (int i = 0; i < CLIENTS; i++) {
        struct client *c = &clients[i];
        if (c->input.fd < 0) continue;
        if (!redraw && c->dirty && c->mapped && !render(c->x, c->y, c->width, c->height+BAR)) return false;
        c->dirty = false;
    }
    redraw = false;
    for (int i = 0; i < CLIENTS; i++) {
        struct client *c = &clients[i];
        if (c->mapped && c->frame && (!SEND(c->input.fd, c->frame, 0, now_ms()) || !delete_id(c, &c->frame)))
            disconnect_client(c);
    }
    return true;
}

static int session(bool demo) {
    unsigned last = now_ms() - 50;
    for (;;) {
        if (!handle_input()) return 0;
        for (int i = 0; i < CLIENTS; i++) {
            struct client *c = &clients[i];
            if (c->input.fd < 0) {
                int fd = accept(listener, NULL, NULL);
                if (fd == -EAGAIN) continue;
                if (fd < 0) return 1;
                memset(c, 0, sizeof(*c));
                c->input.fd = fd;
                c->x = clamp(screen.width/2 + (i ? -40 : -280), 2, screen.width-MAX_WIDTH-2);
                c->y = clamp(screen.height/2 + (i ? -66 : -162), 40, screen.height-MAX_HEIGHT-BAR-40);
            }
            bool visible = c->mapped;
            int width = c->width, height = c->height;
            if (!serve(c)) disconnect_client(c);
            if (!visible && c->mapped) focus = i;
            if (visible != c->mapped || width != c->width || height != c->height) redraw = true;
        }
        if (demo) {
            for (int i = 0; i < CLIENTS; i++) {
                int status;
                if (sys_waitpid(children[i], &status, WNOHANG) != 0) {
                    children[i] = 0;
                    return 1;
                }
            }
        }
        if (!clients[focus].mapped && clients[1-focus].mapped) focus = 1-focus;
        unsigned now = now_ms();
        if (now - last >= 50) {
            if (!present()) return 1;
            last = now;
        }
        sys_yield();
    }
}

int main(int argc, char **argv) {
    bool demo = argc <= 1;
    if (!demo && (argc != 2 || strcmp(argv[1], "--server"))) {
        message("usage: compositor [--server]\n");
        return 1;
    }
    if (sys_wm_info(&screen) || screen.width < 480 || screen.height < 360 || screen.width > 4096) {
        message("compositor: unsupported display\n");
        return 1;
    }
    listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0 || bind(listener, (const struct sockaddr *)&display_addr, sizeof(display_addr)) ||
        listen(listener, CLIENTS)) {
        message("compositor: cannot listen on local socket\n");
        return 1;
    }
    message("wayland: listening on /tmp/wayland-compositor-0\n");
    mx = screen.width/2;
    my = clamp(screen.height/2 + 180, 0, screen.height-1);
    redraw = true;
    int status = 0;
    for (int i = 0; i < CLIENTS; i++) {
        clients[i].input.fd = -1;
        if (demo && (children[i] = launch(i)) < 0) status = 1;
    }
    if (!status) status = session(demo);
    sys_close(listener);
    for (int i = 0; i < CLIENTS; i++) {
        struct client *c = &clients[i];
        if (c->input.fd >= 0 && c->toplevel) SEND(c->input.fd, c->toplevel, 1);
    }
    /* Keep the streams open while clients finish any in-flight commit and
     * destroy their objects. Bound the wait if a demo process has failed. */
    unsigned start = now_ms();
    while (demo && now_ms() - start < 1500) {
        bool running = false;
        for (int i = 0; i < CLIENTS; i++) {
            if (children[i] <= 0) continue;
            int result = 1;
            int pid = sys_waitpid(children[i], &result, WNOHANG);
            if (!pid) running = true;
            else {
                children[i] = 0;
                if (pid < 0 || result) status = 1;
            }
        }
        if (!running) break;
        sys_yield();
    }
    for (int i = 0; i < CLIENTS; i++) {
        disconnect_client(&clients[i]);
        if (children[i] > 0) {
            sys_kill(children[i], 9);
            sys_waitpid(children[i], NULL, 0);
            status = 1;
        }
    }
    sys_clear();
    message(status ? "wayland: session failed\n" : "wayland: session closed\n");
    return status;
}

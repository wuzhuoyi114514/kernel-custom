/* A small Wayland client. Draw only into the shared file. The compositor
 * owns the screen, window placement and input. */
#include "wayland_wire.h"
#include "desktop_draw.h"

enum { DISPLAY = 1, REGISTRY, SYNC, COMPOSITOR_ID, SHM_ID, BASE_ID,
#ifdef __x86_64__
       SEAT_ID, POINTER_ID, KEYBOARD_ID,
#endif
       SURFACE, XDG, TOPLEVEL, POOL, BUFFER, FRAME };
enum { WIDTH = 320, HEIGHT = 200, BYTES = WIDTH * HEIGHT * 4 };
static struct stream input;
static bool landscape;
static uint32_t *mapping;
#ifdef __x86_64__
#include "desktop64_apps.h"
#endif

static bool bind_globals(void) {
    int fd = input.fd;
    if (!SEND(fd, DISPLAY, 1, REGISTRY) || !SEND(fd, DISPLAY, 0, SYNC)) return false;
    unsigned names[GLOBAL_COUNT] = {0};
    bool done = false;
    unsigned start = now_ms();
    for (;;) {
        int n = receive(&input);
        if (n < 0 || now_ms() - start > 5000) return false;
        if (!n) { sys_yield(); continue; }
        unsigned *p = input.data, op = p[1] & 0xffff;
        if (p[0] == REGISTRY && !op && n >= 6 && p[n-1]) {
            const char *name = get_string(p + 3, n - 4);
            if (!name) return false;
            for (int i = 0; i < GLOBAL_COUNT; i++)
                if (!strcmp(name, globals[i])) names[i] = p[2];
        } else if (p[0] == SYNC && !op && n == 3) {
            done = true;
        } else if (done && p[0] == DISPLAY && op == 1 && n == 3 && p[2] == SYNC) {
            consume(&input, n);
            break;
        } else return false;
        consume(&input, n);
    }
    for (unsigned i = 0; i < GLOBAL_COUNT; i++) {
        if (!names[i]) return false;
#ifdef __x86_64__
        if (i == OUTPUT) continue;
#endif
        unsigned request[16] = {REGISTRY, 0, names[i]};
        unsigned n = 3 + put_string(request + 3, globals[i]);
        request[n++] = 1;
        request[n++] = COMPOSITOR_ID + i;
        if (!send_words(fd, request, n)) return false;
    }
    return true;
}

static bool open_window(void) {
    int fd = input.fd;
    unsigned title[16] = {TOPLEVEL, 2};
    const char *name = landscape ? "Horizon  /  02" : "Spectrum  /  01";
#ifdef __x86_64__
    if (app) {
        name = app;
        if (!SEND(fd, SEAT_ID, 0, POINTER_ID) || !SEND(fd, SEAT_ID, 1, KEYBOARD_ID)) return false;
    }
#endif
    unsigned n = 2 + put_string(title + 2, name);
    return SEND(fd, COMPOSITOR_ID, 0, SURFACE) && SEND(fd, BASE_ID, 2, XDG, SURFACE) &&
           SEND(fd, XDG, 1, TOPLEVEL) && send_words(fd, title, n) && SEND(fd, SURFACE, SURFACE_COMMIT);
}

static bool create_pixels(void) {
    int fd = input.fd, file = sys_memfd_create(BYTES);
    if (file < 0) return false;
    mapping = mmap(NULL, BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
    bool sent = mapping != MAP_FAILED && !sys_send_fd(fd, file);
    sys_close(file);
    /* The buffer keeps the storage alive after wl_shm_pool.destroy. */
    return sent && SEND(fd, SHM_ID, 0, POOL, BYTES) &&
           SEND(fd, POOL, 0, BUFFER, 0, WIDTH, HEIGHT, WIDTH * 4, XRGB8888) && SEND(fd, POOL, 1);
}

static bool paint(unsigned tick) {
    int fd = input.fd;
#ifdef __x86_64__
    if (app) paint_app();
    else
#endif
    if (landscape) {
        wallpaper();
        panel(16, 16, 110, 24, 0x24294e);
        text(27, 24, "DUSK / 18:42", 1, 0xffdfd3);
    } else {
        fill(0, 0, WIDTH, HEIGHT, 0x101b30);
        text(20, 20, "SPECTRUM", 2, 0xf2f6ff);
        text(20, 48, "SHARED MEMORY  /  XRGB8888", 1, 0x93abc9);
        for (int y = 76; y < 170; y += 24) fill(20, y, 280, 1, 0x22344e);
        for (int i = 0; i < 28; i++) {
            int phase = (tick + i * 3) % 44;
            int h = 14 + (phase < 22 ? phase : 44 - phase) * 3 + noise(i) % 20;
            unsigned color = blend(0x54e3c5, 0x9a86ff, i * 9);
            fill(20 + i * 10, 172 - h, 7, h, color);
            fill(20 + i * 10, 166 - h, 7, 2, 0xe3eefe);
        }
        fill(20, 180, 280, 2, 0x54e3c5);
        center(160, 188, "wl_surface.frame", 1, 0x93abc9);
    }
    memcpy(mapping, pixels, BYTES);
    return SEND(fd, SURFACE, SURFACE_ATTACH, BUFFER, 0, 0) &&
           SEND(fd, SURFACE, SURFACE_DAMAGE, 0, 0, WIDTH, HEIGHT) &&
           SEND(fd, SURFACE, SURFACE_FRAME, FRAME) && SEND(fd, SURFACE, SURFACE_COMMIT);
}

static bool run(void) {
    int fd = input.fd;
    bool format = false, configured = false, released = false, done = false, reusable = false;
    unsigned start = now_ms(), tick = 0;
    for (;;) {
        int n = receive(&input);
        if (n < 0 || (!configured && now_ms() - start > 5000)) return false;
        if (!n) {
#ifdef __x86_64__
            if (app && needs_frame && released && done && reusable) {
                released = done = reusable = false;
                if (!paint(++tick)) return false;
            } else if (app) nanosleep(&(struct timespec){0,10000000},NULL);
            else
#endif
            sys_yield();
            continue;
        }
        unsigned *p = input.data, op = p[1] & 0xffff;
#ifdef __x86_64__
        if (p[0] == SEAT_ID && !op && n==3) {
            if ((p[2]&3)!=3) return false;
        } else if (p[0] == KEYBOARD_ID || p[0] == POINTER_ID) {
            if (!app || !input_app(p,op,n)) return false;
        } else
#endif
        if (p[0] == SHM_ID && !op && n == 3) {
            if (p[2] == XRGB8888) format = true;
        } else if (p[0] == TOPLEVEL && !op && n == 5 && !p[4]) {
            /* Preferred size is 0 x 0. Keep our own dimensions. */
        } else if (p[0] == XDG && !op && n == 3 && format && !configured) {
            if (!SEND(fd, XDG, 4, p[2]) || !create_pixels() || !paint(tick)) return false;
            configured = true;
        } else if (p[0] == BUFFER && !op && n == 2) {
            released = true;
        } else if (p[0] == FRAME && !op && n == 3) {
            done = true;
        } else if (p[0] == DISPLAY && op == 1 && n == 3) {
            if (p[2] == FRAME) reusable = true;
        } else if (p[0] == TOPLEVEL && op == 1 && n == 2) {
            if (configured) SEND(fd, BUFFER, 0);
            SEND(fd, TOPLEVEL, 0);
            SEND(fd, XDG, 0);
            SEND(fd, SURFACE, SURFACE_DESTROY);
            SEND(fd, BASE_ID, 0);
            return true;
        } else return false;
        consume(&input, n);
#ifdef __x86_64__
        if (app && !needs_frame) continue;
#endif
        if (released && done && reusable) {
            released = done = reusable = false;
            if (!landscape && !paint(++tick)) return false;
        }
    }
}

int main(int argc, char **argv, char **envp) {
#ifdef __x86_64__
    if (argc > 1) open_app(argv[1],envp);
#else
    (void)envp;
#endif
    landscape = argc > 1 && !strcmp(argv[1], "horizon");
    if (sys_wm_info(&screen)) return 1;
    right = screen.width = WIDTH;
    bottom = screen.height = HEIGHT;
    int fd = input.fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (const struct sockaddr *)&display_addr, sizeof(display_addr))) {
        message("wayland-client: no compositor\n");
        return 1;
    }
    bool ok = bind_globals() && open_window() && run();
    if (mapping && mapping != MAP_FAILED) munmap(mapping, BYTES);
    sys_close(fd);
    if (!ok) message("wayland-client: connection or protocol failure\n");
    return !ok;
}

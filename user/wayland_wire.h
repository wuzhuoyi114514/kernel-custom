#ifndef WAYLAND_WIRE_H
#define WAYLAND_WIRE_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <errno.h>
#include <time.h>

static const struct sockaddr_un display_addr = {AF_UNIX, "/tmp/wayland-compositor-0"};
#ifdef __x86_64__
#include "seat_keys.h"
static const char *const globals[] = {"wl_compositor", "wl_shm", "xdg_wm_base", "wl_seat", "wl_output"};
enum { COMPOSITOR, SHM, WM_BASE, SEAT, OUTPUT, GLOBAL_COUNT };
#else
static const char *const globals[] = {"wl_compositor", "wl_shm", "xdg_wm_base"};
enum { COMPOSITOR, SHM, WM_BASE, GLOBAL_COUNT };
#endif
enum { SURFACE_DESTROY, SURFACE_ATTACH, SURFACE_DAMAGE, SURFACE_FRAME, SURFACE_COMMIT = 6 };
enum { ARGB8888, XRGB8888 };

/* Native-endian, 32-bit aligned Wayland messages. The length includes the
 * sender and packed size/opcode. File descriptors travel outside the bytes. */
struct stream {
    int fd;
    uint32_t data[1024];
    unsigned used;
};

static inline unsigned now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) return 0;
    return ts.tv_sec * 1000u + ts.tv_nsec / 1000000u;
}

static inline void message(const char *str) { sys_write(1, str, strlen(str)); }

/* Return a complete message length in words, zero when incomplete, negative
 * on EOF, malformed length or I/O failure. Preserve any following messages. */
static inline int receive(struct stream *s) {
    for (int attempt = 0; ; attempt++) {
        if (s->used >= 8) {
            unsigned len = s->data[1] >> 16;
            if (len < 8 || len % 4 || len > sizeof(s->data)) return -EINVAL;
            if (s->used >= len) return len / 4;
        }
        if (attempt) return 0;
        int n = sys_read(s->fd, (char *)s->data + s->used, sizeof(s->data) - s->used);
        if (n == -EAGAIN) return 0;
        if (n <= 0) return -EPIPE;
        s->used += n;
    }
}

static inline void consume(struct stream *s, unsigned words) {
    s->used -= words * 4;
    memmove(s->data, s->data + words, s->used);
}

/* All replies are small. Disconnect a peer that fills its receive queue
 * instead of blocking every other client behind it. */
static inline bool send_words(int fd, uint32_t *words, unsigned count) {
    unsigned bytes = count * 4;
    words[1] |= bytes << 16;
    return sys_write(fd, words, bytes) == (int)bytes;
}
#define SEND(fd, ...) send_words((fd), (uint32_t[]){__VA_ARGS__}, \
                                sizeof((uint32_t[]){__VA_ARGS__}) / sizeof(uint32_t))

/* Strings include the NUL and are padded to the next word. */
static inline unsigned put_string(uint32_t *dst, const char *str) {
    unsigned len = strlen(str) + 1;
    dst[0] = len;
    dst[(len + 3) / 4] = 0;
    memcpy(dst + 1, str, len);
    return 1 + (len + 3) / 4;
}

static inline const char *get_string(const uint32_t *src, unsigned words) {
    if (!words || !src[0] || src[0] > (words - 1) * 4 ||
        (src[0] + 3) / 4 != words - 1) return NULL;
    const char *str = (const char *)(src + 1);
    if (str[src[0] - 1] || (unsigned)strlen(str) + 1 != src[0]) return NULL;
    return str;
}
#endif

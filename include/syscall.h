#ifndef SYSCALL_H
#define SYSCALL_H

#include <stdint.h>

#define SYS_WRITE 1u
#define SYS_CLEAR 2u
#define SYS_EXIT  3u
#define SYS_READ  4u
#define SYS_READ_RAW 5u
#define SYS_YIELD   6u
#define SYS_EXEC    7u

static inline int sys_read_raw(void) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_READ_RAW)
        : "memory"
    );
    return ret;
}

static inline int sys_write(int fd, const void *buf, uint32_t len) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_WRITE), "b"(fd), "c"(buf), "d"(len)
        : "memory"
    );
    return ret;
}

static inline int sys_clear(void) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_CLEAR)
        : "memory"
    );
    return ret;
}

static inline void sys_exit(int status) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_EXIT), "b"(status)
        : "memory"
    );
    for (;;) {
        __asm__ __volatile__("hlt");
    }
}

static inline void sys_yield(void) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_YIELD)
        : "memory"
    );
}

static inline int sys_read(int fd, void *buf, uint32_t len) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_READ), "b"(fd), "c"(buf), "d"(len)
        : "memory"
    );
    return ret;
}

/* Load and run an ELF program synchronously. The caller is blocked until
   the spawned child exits; the return value is the child's exit status, or
   -1 if the program could not be loaded. */
static inline int sys_exec(const char *filepath) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_EXEC), "b"(filepath)
        : "memory"
    );
    return ret;
}

/* ---- Window System Syscalls ---- */

#define SYS_WM_CREATE   8
#define SYS_WM_DESTROY  9
#define SYS_WM_FILL     10
#define SYS_WM_PUTS     11
#define SYS_WM_READKEY  12
#define SYS_WM_REFRESH  13
#define SYS_WM_RECT     14

struct wm_create_args {
    int x, y, w, h;
    const char *title;
};

struct wm_puts_args {
    int win_id;
    int x, y;
    const char *text;
    uint32_t fg, bg;
};

struct wm_rect_args {
    int win_id;
    int x, y, w, h;
    uint32_t color;
};

static inline int sys_wm_create(struct wm_create_args *args) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_WM_CREATE), "b"(args)
        : "memory"
    );
    return ret;
}

static inline void sys_wm_destroy(int id) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_WM_DESTROY), "b"(id)
        : "memory"
    );
}

static inline void sys_wm_fill(int id, uint32_t color) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_WM_FILL), "b"(id), "c"(color)
        : "memory"
    );
}

static inline void sys_wm_puts(struct wm_puts_args *args) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_WM_PUTS), "b"(args)
        : "memory"
    );
}

static inline void sys_wm_rect(struct wm_rect_args *args) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_WM_RECT), "b"(args)
        : "memory"
    );
}

static inline int sys_wm_readkey(int id) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_WM_READKEY), "b"(id)
        : "memory"
    );
    return ret;
}

static inline void sys_wm_refresh(void) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_WM_REFRESH)
        : "memory"
    );
}

/* ---- Mouse Syscalls ---- */

struct mouse_event {
    int dx;
    int dy;
    uint8_t buttons;
};

#define SYS_MOUSE_READ  15

static inline int sys_mouse_read(struct mouse_event *ev) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_MOUSE_READ), "b"(ev)
        : "memory"
    );
    return ret;
}

#endif

#ifndef FORKTEST_LIBC_H
#define FORKTEST_LIBC_H

#include "../include/syscall.h"
#include "../include/signal.h"

#ifndef NULL
#define NULL ((void *)0)
#endif

typedef int pid_t;
typedef unsigned int size_t;
typedef int ssize_t;

/* Minimal syscall wrappers around the kernel's int 0x80 interface.
 * Only what forktest needs; a real port (musl) comes later. */
static inline pid_t fork(void)   { return sys_fork(); }
static inline int execve(const char *p, char *const a[], char *const e[])
                                      { return sys_execve(p, a, e); }
static inline pid_t waitpid(pid_t pid, int *st, int opt) { return sys_waitpid(pid, st, opt); }
static inline pid_t getpid(void) { return sys_getpid(); }
static inline void exit(int s)   { sys_exit(s); }

static unsigned my_strlen(const char *s);
static void putstr(int fd, const char *s);
static void putdec(int fd, int v);

static inline ssize_t write(int fd, const void *buf, size_t n) {
    return sys_write(fd, buf, (uint32_t)n);
}

/* tiny printf-ish helpers (no libc) */
static inline unsigned my_strlen(const char *s) {
    unsigned n = 0; while (s[n]) n++; return n;
}
static inline void putstr(int fd, const char *s) {
    unsigned n = my_strlen(s);
    write(fd, s, n);
}
static inline void putdec(int fd, int v) {
    char buf[12]; int i = 0; unsigned x;
    if (v < 0) { write(fd, "-", 1); x = (unsigned)-v; } else x = (unsigned)v;
    if (x == 0) buf[i++] = '0';
    while (x) { buf[i++] = '0' + (x % 10); x /= 10; }
    while (i) write(fd, &buf[--i], 1);
}

#endif

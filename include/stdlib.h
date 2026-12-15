#ifndef _STDLIB_H
#define _STDLIB_H

#include <stddef.h>
#include <string.h>
#include <unistd.h>

#define EXIT_FAILURE 1
#define EXIT_SUCCESS 0

static inline void exit(int status) {
    sys_exit(status);
}

static inline int atoi(const char *s) {
    int n = 0;
    int sign = 1;
    while (*s == ' ') s++;
    if (*s == '-') { sign = -1; s++; }
    else if (*s == '+') s++;
    while (*s >= '0' && *s <= '9') {
        n = n * 10 + (*s - '0');
        s++;
    }
    return sign * n;
}

static inline void *malloc(size_t size) {
    if (size == 0) size = 1;
    if (size > INTPTR_MAX - 15) return NULL;
    size = (size + 15) & ~(size_t)15;
    void *ptr = sbrk(size);
    return ptr == (void *)-1 ? NULL : ptr;
}

static inline void free(void *ptr) {
    (void)ptr;
}

static inline void *realloc(void *ptr, size_t size) {
    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return NULL; }
    void *newp = malloc(size);
    if (newp) {
        memcpy(newp, ptr, size);
        free(ptr);
    }
    return newp;
}

#endif

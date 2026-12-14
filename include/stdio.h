#ifndef _STDIO_H
#define _STDIO_H

#include <stddef.h>
#include <unistd.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>

#define EOF (-1)

static inline int putchar(int c) {
    char ch = (char)c;
    if (write(1, &ch, 1) == 1) return c;
    return EOF;
}

static inline int puts(const char *s) {
    size_t len = strlen(s);
    if (write(1, s, len) != (ssize_t)len) return EOF;
    if (write(1, "\n", 1) != 1) return EOF;
    return 1;
}

static inline int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int count = 0;
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            write(1, p, 1);
            count++;
            continue;
        }
        p++;
        switch (*p) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            size_t len = strlen(s);
            write(1, s, len);
            count += len;
            break;
        }
        case 'd': {
            int v = va_arg(ap, int);
            char buf[12];
            int i = 0;
            unsigned u;
            if (v < 0) { buf[i++] = '-'; u = (unsigned)-v; }
            else u = (unsigned)v;
            char tmp[12];
            int j = 0;
            if (u == 0) tmp[j++] = '0';
            while (u) { tmp[j++] = '0' + (u % 10); u /= 10; }
            while (j) buf[i++] = tmp[--j];
            write(1, buf, i);
            count += i;
            break;
        }
        case 'x': {
            unsigned v = va_arg(ap, unsigned);
            char buf[12];
            int i = 0;
            char tmp[12];
            int j = 0;
            if (v == 0) tmp[j++] = '0';
            while (v) {
                int d = v % 16;
                tmp[j++] = d < 10 ? '0' + d : 'a' + d - 10;
                v /= 16;
            }
            while (j) buf[i++] = tmp[--j];
            write(1, buf, i);
            count += i;
            break;
        }
        case 'c': {
            char ch = (char)va_arg(ap, int);
            write(1, &ch, 1);
            count++;
            break;
        }
        default:
            write(1, p, 1);
            count++;
            break;
        }
    }
    va_end(ap);
    return count;
}

#endif

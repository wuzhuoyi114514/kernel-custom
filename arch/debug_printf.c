#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "debug.h"
#include "string.h"

void dbg_printf(const char *fmt, ...) {
    char buf[256];
    int i = 0;
    va_list ap;
    va_start(ap, fmt);
    for (const char *p = fmt; *p && i < 255; p++) {
        if (*p != '%') {
            buf[i++] = *p;
            continue;
        }
        p++;
        switch (*p) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s && i < 255) buf[i++] = *s++;
            break;
        }
        case 'd': {
            int v = va_arg(ap, int);
            char tmp[12];
            int j = 0;
            unsigned u = (v < 0) ? (unsigned)-v : (unsigned)v;
            if (u == 0) tmp[j++] = '0';
            while (u) { tmp[j++] = '0' + (u % 10); u /= 10; }
            if (v < 0) buf[i++] = '-';
            while (j && i < 255) buf[i++] = tmp[--j];
            break;
        }
        case 'x': {
            unsigned v = va_arg(ap, unsigned);
            char tmp[12];
            int j = 0;
            if (v == 0) tmp[j++] = '0';
            while (v && i < 255) {
                int d = v % 16;
                tmp[j++] = (d < 10) ? '0' + d : 'a' + d - 10;
                v /= 16;
            }
            while (j && i < 255) buf[i++] = tmp[--j];
            break;
        }
        case 'c': {
            char ch = (char)va_arg(ap, int);
            buf[i++] = ch;
            break;
        }
        default:
            buf[i++] = *p;
            break;
        }
    }
    buf[i] = '\0';
    va_end(ap);
    console_write(buf);
}

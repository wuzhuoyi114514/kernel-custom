#include "../include/console.h"
#include "../include/dmesg.h"
#include "../include/vga.h"
#include "../include/debug.h"
#include <stdarg.h>

static int log_visible = 0;
static int boot_silent = 0;

void console_init(void) {
    log_visible = 1;
    boot_silent = 0;
}

void console_set_log_visible(int v) {
    log_visible = v ? 1 : 0;
}

int console_log_visible(void) {
    return log_visible;
}

void console_set_boot_silent(int v) {
    boot_silent = v ? 1 : 0;
}

/* Boot is finished: wipe the screen and stop echoing kernel logs to it.
 * The ring buffer keeps everything for later dmesg inspection. */
void boot_clear_log(void) {
    clear_screen();
    console_set_log_visible(0);
}

/* Console engine core: always into the Log Buffer; the screen only
 * receives output while the boot log is visible and not silenced. */
void console_write(const char *msg) {
    if (!msg) return;
    dmesg_write(msg);
    serial_puts(msg);
    if (log_visible && !boot_silent) vga_puts(msg);
}

/* Minimal freestanding printk: formats into a stack buffer, then funnels
 * through the console engine (ring buffer always, screen when visible). */
void printk(const char *fmt, ...) {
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
            while (v && j < 10) {
                int d = v % 16;
                tmp[j++] = (d < 10) ? '0' + d : 'a' + d - 10;
                v /= 16;
            }
            while (j && i < 255) buf[i++] = tmp[--j];
            break;
        }
        case 'p': {
            unsigned v = va_arg(ap, unsigned);
            char tmp[12];
            int j = 0;
            if (v == 0) tmp[j++] = '0';
            while (v && j < 10) {
                int d = v % 16;
                tmp[j++] = (d < 10) ? '0' + d : 'a' + d - 10;
                v /= 16;
            }
            buf[i++] = '0';
            buf[i++] = 'x';
            while (j && i < 255) buf[i++] = tmp[--j];
            break;
        }
        case 'c':
            buf[i++] = (char)va_arg(ap, int);
            break;
        default:
            buf[i++] = *p;
            break;
        }
    }
    buf[i] = '\0';
    va_end(ap);
    console_write(buf);
}
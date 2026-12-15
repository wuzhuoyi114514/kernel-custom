#ifndef DEBUG_H
#define DEBUG_H

#include <stdint.h>
#include "vga.h"
#include "console.h"

void serial_init(void);
void serial_puts(const char *s);
void print_hex(uint32_t v);
void serial_putc(char c);
/* Bounded, nonblocking TX service, called periodically by the PIT. */
void serial_poll(void);
/* Final bounded drain after the i386 panic handler disables timer IRQs. */
void serial_panic_flush(void);
void dbg_printf(const char *fmt, ...);

/* dmesg ring buffer — defined in kernel/dmesg.c */
void dmesg_write(const char *msg);
int  dmesg_is_ready(void);

/* All dbg_* output funnels through the console engine: it always lands in
 * the ring buffer (Log Buffer), and reaches the screen only while the boot
 * log is visible (log_visible) and not silenced (boot_silent). */

static inline void dbg_hex_str(char *buf, uint32_t value) {
    const char *hex = "0123456789ABCDEF";
    buf[0] = '0'; buf[1] = 'x';
    for (int i = 0; i < 8; i++) {
        buf[2 + i] = hex[(value >> (28 - i * 4)) & 0xF];
    }
    buf[10] = '\0';
}

static inline void dbg_prefix(const char *scope) {
    console_write("[");
    console_write(scope);
    console_write("] ");
}

static inline void dbg_msg(const char *scope, const char *msg) {
    dbg_prefix(scope);
    console_write(msg);
    console_write("\n");
}

static inline void dbg_hex(const char *scope, uint32_t value) {
    char buf[11];
    dbg_hex_str(buf, value);
    dbg_prefix(scope);
    console_write(buf);
    console_write("\n");
}

static inline void dbg_kv(const char *scope, const char *key, uint32_t value) {
    char buf[11];
    dbg_hex_str(buf, value);
    dbg_prefix(scope);
    console_write(key);
    console_write("=");
    console_write(buf);
    console_write("\n");
}

/* Severity levels. Higher LOG_LEVEL shows more verbose output:
 *   LOG_LEVEL 1 = warnings only, 2 = + info, 3 = + debug.
 * Default to warnings when the build does not define LOG_LEVEL. */
#ifndef LOG_LEVEL
#define LOG_LEVEL 1
#endif
#define LOG_SEV_DEBUG 3
#define LOG_SEV_INFO  2
#define LOG_SEV_WARN  1

#define dbg_debug(scope, msg)   do { if (LOG_SEV_DEBUG <= LOG_LEVEL) dbg_msg(scope, msg); } while (0)
#define dbg_info(scope, msg)    do { if (LOG_SEV_INFO  <= LOG_LEVEL) dbg_msg(scope, msg); } while (0)
#define dbg_warn(scope, msg)    do { if (LOG_SEV_WARN  <= LOG_LEVEL) dbg_msg(scope, msg); } while (0)
#define dbg_debug_kv(scope, k, v) do { if (LOG_SEV_DEBUG <= LOG_LEVEL) dbg_kv(scope, k, v); } while (0)
#define dbg_info_kv(scope, k, v)  do { if (LOG_SEV_INFO  <= LOG_LEVEL) dbg_kv(scope, k, v); } while (0)
#define dbg_warn_kv(scope, k, v)  do { if (LOG_SEV_WARN  <= LOG_LEVEL) dbg_kv(scope, k, v); } while (0)

#endif

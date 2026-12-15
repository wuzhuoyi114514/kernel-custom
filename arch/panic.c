#include "panic.h"
#include "debug.h"
#include "fb.h"
#include <stddef.h>

#ifndef AG_NATIVE64
static void panic_vga(const struct panic_report *report) {
    vga_set_color(COLOR_WHITE, COLOR_BLACK);
    clear_screen();
    vga_set_color(COLOR_LIGHT_RED, COLOR_BLACK);
    vga_puts("\n  AkaOS / i386                                              SYSTEM HALTED\n");
    vga_set_color(COLOR_WHITE, COLOR_BLACK);
    vga_puts("\n  Kernel panic\n\n  ");
    vga_puts(report->reason);
    vga_puts("\n\n");
    for (unsigned i = 0; i < PANIC_MAX_FIELDS && report->fields[i].label; i++) {
        vga_set_color(COLOR_LIGHT_CYAN, COLOR_BLACK);
        vga_puts("  ");
        vga_puts(report->fields[i].label);
        vga_set_color(COLOR_WHITE, COLOR_BLACK);
        vga_puts("  ");
        vga_puts(report->fields[i].value);
        vga_putc('\n');
    }
    vga_set_color(COLOR_LIGHT_GRAY, COLOR_BLACK);
    vga_puts("\n  Record this error before restarting.\n");
}
#endif

_Noreturn void panic_halt(const struct panic_report *report) {
    static unsigned active;
    __asm__ volatile("cli" ::: "memory");
    /* Only the first fault owns the display. Never wait for the kernel lock. */
    if (!__atomic_exchange_n(&active, 1, __ATOMIC_RELAXED)) {
        serial_puts("\r\nPANIC ");
        serial_puts(report->reason);
        serial_puts("\r\n");
        for (unsigned i = 0; i < PANIC_MAX_FIELDS && report->fields[i].label; i++) {
            serial_puts(report->fields[i].label);
            serial_puts("=");
            serial_puts(report->fields[i].value);
            serial_puts("\r\n");
        }
        serial_puts("System halted\r\n");
#ifndef AG_NATIVE64
        serial_panic_flush();
        if (!g_fb_ready) panic_vga(report);
#endif
        if (g_fb_ready) panic_screen(report);
    }
    for (;;) __asm__ volatile("cli; hlt");
}

_Noreturn void panic(const char *msg) {
    panic_halt(&(struct panic_report){.reason = msg});
}

/* No allocator, scheduler or printf dependency on the exception stack. */
static const char *hex(char *buf, uintptr_t value) {
    buf[0] = '0';
    buf[1] = 'x';
    for (unsigned i = 0; i < 2 * sizeof(value); i++) {
        buf[2 * sizeof(value) + 1 - i] = "0123456789abcdef"[value & 15];
        value >>= 4;
    }
    buf[2 * sizeof(value) + 2] = 0;
    return buf;
}

_Noreturn void panic_exception(unsigned vector, uintptr_t ip, uintptr_t error, uintptr_t cr2) {
    static const char *const names[32] = {
        [0] = "#DE Divide error", [1] = "#DB Debug", [2] = "NMI", [3] = "#BP Breakpoint",
        [4] = "#OF Overflow", [5] = "#BR Bound range exceeded", [6] = "#UD Invalid opcode",
        [7] = "#NM Device not available", [8] = "#DF Double fault", [10] = "#TS Invalid TSS",
        [11] = "#NP Segment not present", [12] = "#SS Stack fault", [13] = "#GP General protection",
        [14] = "#PF Page fault", [16] = "#MF Floating point", [17] = "#AC Alignment check",
        [18] = "#MC Machine check", [19] = "#XM SIMD exception", [21] = "#CP Control protection",
    };
    char addr[2 * sizeof(ip) + 3], code[sizeof(addr)], fault[sizeof(addr)];
    char number[] = "00";
    number[0] += vector / 10;
    number[1] += vector % 10;
    const char *name = vector < 32 ? names[vector] : NULL;
    panic_halt(&(struct panic_report){
        .reason = name ? name : "kernel exception",
        .fields = {{"Vector", number}, {sizeof(ip) == 8 ? "RIP" : "EIP", hex(addr, ip)},
                   {"Error", hex(code, error)}, {vector == 14 ? "CR2" : NULL, hex(fault, cr2)}},
    });
}

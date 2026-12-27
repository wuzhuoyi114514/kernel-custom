#include "kernel.h"
#include <fb.h>
#include <disk.h>
#include <net.h>
#include <fbcon.h>
#include <panic.h>
#include <keyboard.h>
#include <usb.h>
#include <stdarg.h>

void *memcpy(void *d, const void *s, size_t n) {
    void *p = d;
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n)::"memory");
    return p;
}
void *memset(void *d, int x, size_t n) {
    void *p = d;
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(x) : "memory");
    return p;
}
int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = a, *y = b;
    for (size_t i = 0; i < n; i++)
        if (x[i] != y[i]) return x[i] - y[i];
    return 0;
}
void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0,%1" ::"a"(val), "Nd"(port));
}
void outw(uint16_t port, uint16_t val) {
    __asm__ volatile("outw %0,%1" ::"a"(val), "Nd"(port));
}
uint8_t inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(port));
    return v;
}
#define COM 0x3f8
static bool quiet_boot;
char boot_cmdline[2048]; /* Same capacity as the EFI handoff, including NUL. */

void serial_putc(char c) {
    for (unsigned n = 0; n < 100000; n++) {
        if (inb(COM + 5) & 32) {
            outb(COM, c);
            return;
        }
    }
}
void serial_puts(const char *s) {
    while (*s)
        serial_putc(*s++);
}
static void serial_bytes(const char *s, unsigned n) {
    for (unsigned i = 0; i < n; i++) {
        if (s[i] == '\n') serial_putc('\r');
        serial_putc(s[i]);
    }
}
void console_bytes(const char *s, unsigned n) {
    if (g_fb_ready && !quiet_boot && !display_active()) fbcon_write(s, n);
    serial_bytes(s, n);
}

/* Replies belong to the querying program, never the next shell or login. */
static void terminal_reply(void *owner, unsigned row, unsigned col) {
    struct process *p = owner;
    char reply[32];
    int len = row ? format(reply, sizeof(reply), "\033[%u;%uR", (uint64_t)row, (uint64_t)col)
                  : format(reply, sizeof(reply), "\033[?6c");
    if (p->tty_pending + len > sizeof(p->tty_reply)) return;
    memcpy(p->tty_reply + p->tty_pending, reply, len);
    p->tty_pending += len;
    wake(WAIT_INPUT, NULL);
    wake(WAIT_EVENT, NULL);
}

void terminal_bytes(struct process *p, const char *s, unsigned n) {
    if (g_fb_ready && !quiet_boot && !display_active()) fbcon_terminal(s, n, terminal_reply, p);
    serial_bytes(s, n);
}

void console_write(const char *s) {
    console_bytes(s, strlen(s));
}

/* Integer arguments to %u and %x are uint64_t. */
static int render(char *s, size_t cap, const char *fmt, va_list args) {
    size_t n = 0;
    if (!cap) return 0;
    while (*fmt && n < cap - 1) {
        if (*fmt != '%') {
            s[n++] = *fmt++;
            continue;
        }
        fmt++;
        if (*fmt == 's') {
            const char *p = va_arg(args, const char *);
            while (*p && n < cap - 1)
                s[n++] = *p++;
        } else {
            char buf[24];
            unsigned i = 0, base = *fmt == 'x' ? 16 : 10;
            uint64_t v = va_arg(args, uint64_t);
            do {
                buf[i++] = "0123456789abcdef"[v % base];
                v /= base;
            } while (v);
            while (i && n < cap - 1)
                s[n++] = buf[--i];
        }
        if (*fmt) fmt++;
    }
    s[n] = 0;
    return n;
}
int format(char *s, size_t n, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int len = render(s, n, fmt, args);
    va_end(args);
    return len;
}
void print(const char *fmt, ...) {
    char msg[512];
    va_list args;
    va_start(args, fmt);
    int n = render(msg, sizeof(msg), fmt, args);
    va_end(args);
    console_bytes(msg, n);
}
_Noreturn void panic64(const char *msg) {
    panic(msg);
}

/* The native console polls i8042 and COM1 from the boot CPU's timer. */
extern void mouse_handler(void);
extern void keyboard_handler(void);
void poll_input(void) {
    usb_tick(1000 / HZ);
    net_tick();
    audio_tick();
    for (int i = 0; i < 32; i++) {
        uint8_t status = inb(0x64);
        if (!(status & 1) || status == 255) break;
        if (status & 32)
            mouse_handler();
        else
            keyboard_handler();
    }
    for (int i = 0; i < 64 && (inb(COM + 5) & 1); i++) {
        char c = inb(COM);
        if (!display_active()) keyboard_buffer_push(c == '\r' ? '\n' : c);
    }
    /* Retry an input syscall periodically for process-context HID hotplug. */
    if (keyboard_pending() || ticks % (HZ / 10) == 0) wake(WAIT_INPUT, NULL);
}

static int parse_cmdline(const struct multiboot_info *mb, char init[PATH_LEN]) {
    int drive = -1;
    if (!(mb->flags & 4) || !mb->cmdline) return drive;
    strncpy(boot_cmdline, (const char *)(uintptr_t)mb->cmdline, sizeof(boot_cmdline) - 1);
    int len = strlen(boot_cmdline);
    while (len && boot_cmdline[len - 1] <= ' ') boot_cmdline[--len] = 0;

    /* Temporarily terminate each argument, preserving the line for /proc/cmdline. */
    for (char *p = boot_cmdline; *p;) {
        while (*p && *p <= ' ') p++;
        char *arg = p;
        while (*p > ' ') p++;
        char sep = *p;
        *p = 0;
        if (!strcmp(arg, "root=/dev/sda")) drive = 0;
        else if (!strcmp(arg, "root=/dev/sdb")) drive = 1;
        else if (!strcmp(arg, "root=/dev/nvme0n1")) drive = DISK_NVME;
        else if (!strcmp(arg, "root=/dev/usb0")) drive = DISK_USB;
        else if (!strcmp(arg, "quiet") || !strcmp(arg, "boot_silent")) quiet_boot = true;
        else if (!strncmp(arg, "init=", 5)) {
            strncpy(init, arg + 5, PATH_LEN - 1);
            init[PATH_LEN - 1] = 0;
        }
        *p = sep;
    }
    return drive;
}

_Noreturn void kmain64(uint64_t magic, struct multiboot_info *mb) {
    outb(COM + 1, 0);
    outb(COM + 3, 128);
    outb(COM, 1);
    outb(COM + 1, 0);
    outb(COM + 3, 3);
    outb(COM + 2, 0xc7);
    outb(COM + 4, 11);
    print("AkaOS native x86_64\n");
    if (magic != 0x2badb002 || !mb) panic64("bad boot information");
    char init[PATH_LEN] = "/sbin/init";
    int drive = parse_cmdline(mb, init);
    memory_start(mb);
    if ((mb->flags & (1 << 12)) && mb->framebuffer_bpp == 32 && mb->framebuffer_addr < max_phys &&
        (uint64_t)mb->framebuffer_height * mb->framebuffer_pitch <=
            max_phys - mb->framebuffer_addr) {
        fb_set_rgb_order(mb->framebuffer_red_field_position == 0);
        fb_init(mb->framebuffer_addr, mb->framebuffer_width, mb->framebuffer_height,
                mb->framebuffer_pitch, 32);
        fbcon_init();
    }
    keyboard_init();
    mouse_init();
    usb_init();
    net_init(true);
    audio_init();
    gpu_init();
    user_pci_init(mb);
    fs_start(mb, drive);
    cpu_start(mb);
    kernel_lock(&cpus[0]);
    start_init(init);
    quiet_boot = false;
    kernel_unlock();
    idle(cpus[0].top);
}

/* Legacy PCI configuration, USB and ATA port I/O. */
uint16_t inw(uint16_t port) {
    uint16_t v;
    __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(port));
    return v;
}
uint32_t inl(uint16_t port) {
    uint32_t v;
    __asm__ volatile("inl %1,%0" : "=a"(v) : "Nd"(port));
    return v;
}
void outl(uint16_t port, uint32_t val) {
    __asm__ volatile("outl %0,%1" ::"a"(val), "Nd"(port));
}
void insw(uint16_t port, void *p, uint32_t n) {
    __asm__ volatile("rep insw" : "+D"(p), "+c"(n) : "d"(port) : "memory");
}
void outsw(uint16_t port, const void *p, uint32_t n) {
    __asm__ volatile("rep outsw" : "+S"(p), "+c"(n) : "d"(port) : "memory");
}
void *memmove(void *d, const void *s, size_t n) {
    if ((uintptr_t)d <= (uintptr_t)s) return memcpy(d,s,n);
    uint8_t *target=d;
    const uint8_t *source=s;
    while (n) { n--; target[n]=source[n]; }
    return d;
}

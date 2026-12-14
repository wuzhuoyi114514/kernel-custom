#include <stdint.h>

#define COM1 0x3F8

static inline void outb(uint16_t port, uint8_t value) {
    __asm__ volatile ("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t value;
    __asm__ volatile ("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static void serial_init(void) {
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x03);
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x0B);
}

static void serial_putc(char c) {
    uint32_t timeout = 1000000;
    while (timeout-- && !(inb(COM1 + 5) & 0x20)) { }
    if (timeout) outb(COM1, (uint8_t)c);
}

static void serial_puts(const char *s) {
    while (*s) serial_putc(*s++);
}

static void serial_hex(uint64_t value) {
    static const char digits[] = "0123456789abcdef";
    for (int shift = 60; shift >= 0; shift -= 4)
        serial_putc(digits[(value >> shift) & 0xF]);
}

__attribute__((noreturn))
void kmain64(uint64_t multiboot_magic, uint64_t multiboot_info) {
    __asm__ volatile ("cli");
    serial_init();
    serial_puts("Antigravity OS: entered native x86-64 kernel\r\n");
    serial_puts("Multiboot magic: 0x");
    serial_hex(multiboot_magic);
    serial_puts("\r\nMultiboot info: 0x");
    serial_hex(multiboot_info);
    serial_puts("\r\n");
    for (;;) __asm__ volatile ("hlt");
}

#define SYS_WRITE 1
#define SYS_EXIT  3

void _start() {
    const char msg[] = "Hello, World!\n";
    __asm__ volatile (
        "int $0x80"
        :
        : "a"(SYS_WRITE), "b"(1), "c"(msg), "d"(14)
        : "memory"
    );
    __asm__ volatile (
        "int $0x80"
        :
        : "a"(SYS_EXIT), "b"(0)
        : "memory"
    );
    for (;;) __asm__("hlt");
}

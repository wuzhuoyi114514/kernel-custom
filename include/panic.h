#ifndef PANIC_H
#define PANIC_H

#include <stdint.h>

/* All strings are borrowed until the CPU halts. Unused fields are zero. */
#define PANIC_MAX_FIELDS 4
struct panic_report {
    const char *reason;
    struct { const char *label, *value; } fields[PANIC_MAX_FIELDS];
};

void panic_screen(const struct panic_report *report);
_Noreturn void panic_halt(const struct panic_report *report);
_Noreturn void panic_exception(unsigned vector, uintptr_t ip, uintptr_t error, uintptr_t cr2);
_Noreturn void panic(const char *msg);

#endif

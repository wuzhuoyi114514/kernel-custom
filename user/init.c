#include "syscall.h"

void _start() {
    for (;;) {
        sys_exec("/shell.elf");
    }
}

#include "syscall.h"

void _start(void) {
    sys_write(1, "SHELL START\n", 12);

    while (1) {
        sys_write(1, "LOOP\n", 5);
        for (volatile int i = 0; i < 100000000; i++);
    }
}

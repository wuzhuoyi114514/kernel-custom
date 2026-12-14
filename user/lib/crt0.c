#include <stdlib.h>

int errno = 0;

extern int main(int argc, char **argv, char **envp);

__attribute__((used, noinline, noreturn))
static void crt_start(unsigned *initial_stack) {
    int argc = (int)initial_stack[0];
    char **argv = (char **)(initial_stack + 1);
    char **envp = argv + argc + 1;
    exit(main(argc, argv, envp));
    __builtin_unreachable();
}

/* Preserve the loader's ESP before a C prologue can move it. */
__attribute__((naked, noreturn)) void _start(void) {
    __asm__(
        "xor %ebp, %ebp\n"
        "mov %esp, %eax\n"
        "and $-16, %esp\n"
        "sub $12, %esp\n"
        "push %eax\n"
        "call crt_start\n"
        "ud2\n"
    );
}

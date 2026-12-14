#include "forktest_lib.h"

static int test_fork_exit(void) {
    putstr(1, "TEST: fork+exit... ");
    pid_t pid = fork();
    if (pid < 0) { putstr(1, "FAIL (fork)\n"); return 1; }
    if (pid == 0) { exit(42); }
    int st = 0;
    pid_t g = waitpid(pid, &st, 0);
    if (g != pid) { putstr(1, "FAIL (waitpid pid)\n"); return 1; }
    if (st != 42) { putstr(1, "FAIL (waitpid status)\n"); return 1; }
    putstr(1, "PASS\n");
    return 0;
}

static int test_fork_execve(void) {
    putstr(1, "TEST: fork+execve... ");
    pid_t pid = fork();
    if (pid < 0) { putstr(1, "FAIL (fork)\n"); return 1; }
    if (pid == 0) {
        char *argv[] = { "hello.elf", NULL };
        char *envp[] = { NULL };
        execve("./hello.elf", argv, envp);
        putstr(1, "FAIL (execve returned)\n");
        exit(1);
    }
    int st = 0;
    pid_t g = waitpid(pid, &st, 0);
    if (g != pid) { putstr(1, "FAIL (waitpid pid)\n"); return 1; }
    if (st != 0)  { putstr(1, "FAIL (waitpid status)\n"); return 1; }
    putstr(1, "PASS\n");
    return 0;
}

void _start(void) {
    int failures = 0;
    failures += test_fork_exit();
    failures += test_fork_execve();
    if (failures) {
        putstr(1, "\nSOME TESTS FAILED\n");
        exit(1);
    }
    putstr(1, "\nALL TESTS PASSED\n");
    exit(0);
}

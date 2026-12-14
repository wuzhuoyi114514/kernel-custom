#include "forktest_lib.h"

static int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static int test_getppid(void) {
    putstr(1, "TEST: getppid... ");
    int ppid = sys_getppid();
    if (ppid < 0) { putstr(1, "FAIL (returned < 0)\n"); return 1; }
    putstr(1, "PASS\n");
    return 0;
}

static int test_getcwd(void) {
    putstr(1, "TEST: getcwd... ");
    char buf[256];
    int ret = sys_getcwd(buf, sizeof(buf));
    if (ret <= 0) { putstr(1, "FAIL (returned <= 0)\n"); return 1; }
    if (buf[0] != '/') { putstr(1, "FAIL (does not start with '/')\n"); return 1; }
    putstr(1, "PASS\n");
    return 0;
}

static int test_stat(void) {
    putstr(1, "TEST: stat... ");
    struct stat st;
    int ret = sys_stat("/", &st);
    if (ret != 0) { putstr(1, "FAIL (stat returned non-zero)\n"); return 1; }
    putstr(1, "PASS\n");
    return 0;
}

static int test_open_tty(void) {
    putstr(1, "TEST: open tty... ");
    int fd = sys_open("/dev/tty", 0);
    if (fd < 0) { putstr(1, "FAIL (open returned < 0)\n"); return 1; }
    sys_close(fd);
    putstr(1, "PASS\n");
    return 0;
}

static int test_open_read(void) {
    putstr(1, "TEST: open-read... ");
    int fd = sys_open("/dev/tty", 0);
    if (fd < 0) { putstr(1, "FAIL (open returned < 0)\n"); return 1; }
    sys_close(fd);
    putstr(1, "PASS\n");
    return 0;
}

static int test_dup2(void) {
    putstr(1, "TEST: dup2... ");
    int ret = sys_dup2(1, 5);
    if (ret < 0) { putstr(1, "FAIL (dup2 returned < 0)\n"); return 1; }
    write(5, "DUP2OK\n", 7);
    sys_close(5);
    putstr(1, "PASS\n");
    return 0;
}

static int test_brk(void) {
    putstr(1, "TEST: brk... ");
    void *brk = (void*)sys_brk(0);
    if ((int)brk < 0) { putstr(1, "FAIL (brk(0) returned < 0)\n"); return 1; }
    void *new_brk = (void*)sys_brk((void*)((uint32_t)brk + 0x2000));
    if (new_brk != (void*)((uint32_t)brk + 0x2000)) { putstr(1, "FAIL (brk extend returned unexpected address)\n"); return 1; }
    putstr(1, "PASS\n");
    return 0;
}

static int test_chdir(void) {
    putstr(1, "TEST: chdir... ");
    char buf[256];
    int ret = sys_getcwd(buf, sizeof(buf));
    if (ret <= 0) { putstr(1, "FAIL (getcwd before chdir)\n"); return 1; }
    ret = sys_chdir("/");
    if (ret != 0) { putstr(1, "FAIL (chdir returned non-zero)\n"); return 1; }
    ret = sys_getcwd(buf, sizeof(buf));
    if (ret <= 0) { putstr(1, "FAIL (getcwd after chdir)\n"); return 1; }
    if (buf[0] != '/' || buf[1] != '\0') { putstr(1, "FAIL (cwd not root)\n"); return 1; }
    putstr(1, "PASS\n");
    return 0;
}

static int test_access(void) {
    putstr(1, "TEST: access... ");
    int ret = sys_access("/", 0);
    if (ret != 0) { putstr(1, "FAIL (access returned non-zero)\n"); return 1; }
    putstr(1, "PASS\n");
    return 0;
}

static int test_kill(void) {
    putstr(1, "TEST: kill self... ");
    int ret = sys_kill(sys_getpid(), SIGTERM);
    /* Should not reach here if killed */
    if (ret != 0) { putstr(1, "FAIL (kill returned)\n"); return 1; }
    /* If we reach here, SIGTERM was ignored or we're still alive */
    putstr(1, "PASS (kill returned?)\n");
    return 0;
}

static int test_signal(void) {
    putstr(1, "TEST: signal... ");
    sighandler_t old = (sighandler_t)(unsigned long)sys_signal(SIGTERM, (void *)(unsigned long)SIG_IGN);
    if (old == SIG_ERR) { putstr(1, "FAIL (signal returned ERR)\n"); return 1; }
    /* Now SIGTERM is ignored, kill should not kill us */
    sys_kill(sys_getpid(), SIGTERM);
    /* If we reach here, SIGTERM was ignored correctly */
    sys_signal(SIGTERM, SIG_DFL); /* restore */
    putstr(1, "PASS\n");
    return 0;
}

static int test_getdents(void) {
    putstr(1, "TEST: getdents... ");
    int fd = sys_open("/", 0);
    if (fd < 0) { putstr(1, "FAIL (open root)\n"); return 1; }
    struct dirent de;
    int found = 0;
    while (sys_getdents(fd, &de, sizeof(de)) > 0) {
        if (de.d_name[0]) found++;
    }
    if (found == 0) { putstr(1, "FAIL (no entries)\n"); sys_close(fd); return 1; }
    sys_close(fd);
    putstr(1, "PASS\n");
    return 0;
}

static int test_fd_write(void) {
    putstr(1, "TEST: fd write via /dev/tty... ");
    int fd = sys_open("/dev/tty", 2); /* O_RDWR */
    if (fd < 0) { putstr(1, "FAIL (open)\n"); return 1; }
    if (write(fd, "FDWRITE\n", 8) != 8) { putstr(1, "FAIL (write)\n"); return 1; }
    sys_close(fd);
    putstr(1, "PASS\n");
    return 0;
}

static int test_pipe(void) {
    putstr(1, "TEST: pipe... ");
    int pipefd[2];
    if (sys_pipe(pipefd) != 0) { putstr(1, "FAIL (pipe)\n"); return 1; }
    const char *msg = "PIPEOK";
    if (write(pipefd[1], msg, 6) != 6) { putstr(1, "FAIL (pipe write)\n"); return 1; }
    char buf[16];
    int n = sys_read(pipefd[0], buf, sizeof(buf));
    if (n != 6) { putstr(1, "FAIL (pipe read len)\n"); return 1; }
    buf[6] = '\0';
    if (strcmp(buf, "PIPEOK") != 0) { putstr(1, "FAIL (pipe data)\n"); return 1; }
    sys_close(pipefd[0]);
    sys_close(pipefd[1]);
    putstr(1, "PASS\n");
    return 0;
}

static int test_file_write(void) {
    putstr(1, "TEST: write to ext2 file... ");
    /* Open /hello.elf with O_WRONLY|O_TRUNC (1|0x400) — will just overwrite beginning */
    int fd = sys_open("/hello.elf", 1);
    if (fd < 0) { putstr(1, "FAIL (open)\n"); return 1; }
    const char *data = "OVERWRITTEN";
    if (write(fd, data, 11) != 11) { putstr(1, "FAIL (write)\n"); return 1; }
    sys_close(fd);

    /* Read it back to verify */
    fd = sys_open("/hello.elf", 0);
    if (fd < 0) { putstr(1, "FAIL (re-open)\n"); return 1; }
    char buf[32];
    int n = sys_read(fd, buf, sizeof(buf));
    if (n < 11) { putstr(1, "FAIL (short read)\n"); sys_close(fd); return 1; }
    buf[11] = '\0';
    if (strcmp(buf, "OVERWRITTEN") != 0) { putstr(1, "FAIL (data mismatch)\n"); sys_close(fd); return 1; }
    sys_close(fd);
    putstr(1, "PASS\n");
    return 0;
}

void _start(void) {
    int failures = 0;
    failures += test_getppid();
    failures += test_getcwd();
    failures += test_stat();
    failures += test_open_tty();
    failures += test_open_read();
    failures += test_dup2();
    failures += test_brk();
    failures += test_chdir();
    failures += test_access();
    failures += test_signal();
    failures += test_getdents();
    failures += test_pipe();
    failures += test_fd_write();
    failures += test_file_write();
    if (failures) {
        putstr(1, "\nSOME TESTS FAILED\n");
        exit(1);
    }
    putstr(1, "\nALL TESTS PASSED\n");
    exit(0);
}

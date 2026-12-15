#include "forktest_lib.h"
#include "../include/fcntl.h"

/* Filesystem write tests: create files, write data, read it back,
   exercise multi-block files and O_TRUNC. */

static int failures = 0;

static void report(const char *name, int ok) {
    putstr(1, name);
    putstr(1, ok ? " PASS\n" : " FAIL\n");
    if (!ok) failures++;
}

static int fread_verify(int fd, const char *expect, unsigned len) {
    char buf[4096];
    unsigned got = 0;
    while (got < len) {
        int n = sys_read(fd, buf + got, len - got);
        if (n <= 0) break;
        got += (unsigned)n;
    }
    if (got != len) return 0;
    for (unsigned i = 0; i < len; i++) {
        if (buf[i] != expect[i]) return 0;
    }
    return 1;
}

void _start(void) {
    putstr(1, "=== fstest: ext2 write ===\n");

    /* 1. mkdir */
    int ok = sys_mkdir("/testdir") == 0;
    report("mkdir /testdir", ok);

    /* 2. create + write a small file */
    int fd = open("/testdir/a.txt", O_CREAT | O_WRONLY);
    report("open create a.txt", fd >= 0);
    if (fd >= 0) {
        const char *data = "Hello AkaOS!\n";
        int n = sys_write(fd, data, sizeof("Hello AkaOS!\n") - 1);
        report("write a.txt", n == sizeof("Hello AkaOS!\n") - 1);
        sys_close(fd);
    }

    /* 3. read it back */
    fd = open("/testdir/a.txt", O_RDONLY);
    report("open a.txt rdonly", fd >= 0);
    if (fd >= 0) {
        report("readback a.txt", fread_verify(fd, "Hello AkaOS!\n", sizeof("Hello AkaOS!\n") - 1));
        sys_close(fd);
    }

    /* 4. write a multi-block file (> 1 KiB, several direct blocks) */
    static char pattern[3000];
    for (unsigned i = 0; i < sizeof(pattern); i++) pattern[i] = (char)(i * 7);
    fd = open("/testdir/big.txt", O_CREAT | O_WRONLY);
    report("open create big.txt", fd >= 0);
    if (fd >= 0) {
        int n = sys_write(fd, pattern, sizeof(pattern));
        report("write big.txt (3000B)", n == (int)sizeof(pattern));
        sys_close(fd);
    }

    /* 5. read the multi-block file back */
    fd = open("/testdir/big.txt", O_RDONLY);
    report("open big.txt rdonly", fd >= 0);
    if (fd >= 0) {
        report("readback big.txt", fread_verify(fd, pattern, sizeof(pattern)));
        sys_close(fd);
    }

    /* 6. O_TRUNC */
    fd = open("/testdir/a.txt", O_WRONLY | O_TRUNC);
    report("open a.txt trunc", fd >= 0);
    if (fd >= 0) {
        int n = sys_write(fd, "x", 1);
        report("write after trunc", n == 1);
        sys_close(fd);
    }
    fd = open("/testdir/a.txt", O_RDONLY);
    if (fd >= 0) {
        report("a.txt truncated size", fread_verify(fd, "x", 1));
        sys_close(fd);
    }

    putstr(1, failures ? "=== FSTEST: FAILURES ===\n" : "=== FSTEST: ALL PASS ===\n");
    exit(failures ? 1 : 0);
}
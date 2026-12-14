/* pipetest.c — exercise the Linux 0.01-style blocking pipe semantics:
 *   1. a reader blocks until a writer produces data
 *   2. a writer blocks when the 4096-byte buffer is full and the reader
 *      must drain it (multi-write > PIPE_BUF)
 *   3. a reader sees EOF (read == 0) once the write end is closed
 */
#include "forktest_lib.h"
#include "../include/fcntl.h"

#define TOT (8000u)

static int read_all(int fd, unsigned char *buf, int n) {
    int got = 0;
    while (got < n) {
        int r = sys_read(fd, buf + got, n - got);
        if (r <= 0) break;
        got += r;
    }
    return got;
}

/* 1. Reader blocks until the child writes. */
static void test_blocking_read(void) {
    putstr(1, "TEST: blocking read... ");
    int p[2];
    if (sys_pipe(p) != 0) { putstr(1, "FAIL(pipe)\n"); return; }
    pid_t pid = fork();
    if (pid < 0) { putstr(1, "FAIL(fork)\n"); return; }

    if (pid == 0) {
        sys_close(p[0]);
        sys_yield(); sys_yield(); sys_yield();   /* let parent block first */
        sys_write(p[1], "HELLO", 5);
        sys_close(p[1]);
        exit(0);
    }

    sys_close(p[1]);
    char buf[16];
    int n = sys_read(p[0], buf, sizeof(buf));    /* must block until "HELLO" */
    if (n != 5 || buf[0] != 'H') {
        putstr(1, "FAIL(");
        putdec(1, n);
        putstr(1, ")\n");
    } else {
        putstr(1, "OK\n");
    }
    sys_close(p[0]);
    int st; waitpid(pid, &st, 0);
}

/* 2. Writer blocks once the pipe fills; reader drains > 4096 bytes. */
static void test_blocking_write(void) {
    putstr(1, "TEST: blocking write... ");
    int p[2];
    if (sys_pipe(p) != 0) { putstr(1, "FAIL(pipe)\n"); return; }
    pid_t pid = fork();
    if (pid < 0) { putstr(1, "FAIL(fork)\n"); return; }

    if (pid == 0) {
        sys_close(p[0]);
        unsigned char c = 0;
        for (unsigned i = 0; i < TOT; i++) {
            if (sys_write(p[1], &c, 1) != 1) {
                putstr(1, "CHILD WRITE FAIL\n");
                exit(1);
            }
            c = (unsigned char)((c + 7) & 0xFF);
        }
        sys_close(p[1]);
        exit(0);
    }

    sys_close(p[1]);
    static unsigned char buf[TOT];
    int got = read_all(p[0], buf, TOT);
    sys_close(p[0]);

    unsigned char c = 0;
    int bad = 0;
    for (unsigned i = 0; i < (unsigned)got; i++) {
        if (buf[i] != c) { bad = 1; break; }
        c = (unsigned char)((c + 7) & 0xFF);
    }

    if (got != (int)TOT || bad) {
        putstr(1, "FAIL(got=");
        putdec(1, got);
        putstr(1, ")\n");
    } else {
        putstr(1, "OK\n");
    }
    int st; waitpid(pid, &st, 0);
}

/* 3. After the writer exits, read returns 0 (EOF). */
static void test_eof(void) {
    putstr(1, "TEST: EOF after writer exit... ");
    int p[2];
    if (sys_pipe(p) != 0) { putstr(1, "FAIL(pipe)\n"); return; }
    pid_t pid = fork();
    if (pid < 0) { putstr(1, "FAIL(fork)\n"); return; }

    if (pid == 0) {
        sys_close(p[0]);
        sys_write(p[1], "XY", 2);
        sys_close(p[1]);
        exit(0);
    }

    sys_close(p[1]);
    char buf[8];
    int n1 = sys_read(p[0], buf, sizeof(buf));
    int n2 = sys_read(p[0], buf, sizeof(buf));
    sys_close(p[0]);
    if (n1 != 2 || n2 != 0) {
        putstr(1, "FAIL(n1=");
        putdec(1, n1);
        putstr(1, ",n2=");
        putdec(1, n2);
        putstr(1, ")\n");
    } else {
        putstr(1, "OK\n");
    }
    int st; waitpid(pid, &st, 0);
}

/* 4. Shell-style wiring: `a | b` — upstream writes to fd 1 (dup2'd to the
 *    pipe write end), downstream reads from fd 0 (dup2'd to the read end).
 *    This is exactly what sh.c does for pipelines. */
static int my_cmp(const char *a, const char *b, int n) {
    for (int i = 0; i < n; i++) if (a[i] != b[i]) return 1;
    return 0;
}

static void test_dup2_pipeline(void) {
    putstr(1, "TEST: dup2 pipeline (a|b)... ");
    int p[2];
    if (sys_pipe(p) != 0) { putstr(1, "FAIL(pipe)\n"); return; }
    pid_t pid = fork();
    if (pid < 0) { putstr(1, "FAIL(fork)\n"); return; }

    if (pid == 0) {
        sys_close(p[0]);
        if (sys_dup2(p[1], 1) != 1) { putstr(1, "FAIL(dup2)\n"); exit(1); }
        sys_close(p[1]);
        write(1, "PIPED-OK", 8);
        exit(0);
    }

    sys_close(p[1]);
    if (sys_dup2(p[0], 0) != 0) { putstr(1, "FAIL(dup2)\n"); }
    sys_close(p[0]);
    char buf[16];
    int n = sys_read(0, buf, sizeof(buf));
    if (n != 8 || my_cmp(buf, "PIPED-OK", 8)) {
        putstr(1, "FAIL(n=");
        putdec(1, n);
        putstr(1, ")\n");
    } else {
        putstr(1, "OK\n");
    }
    int st; waitpid(pid, &st, 0);
}

/* 5. File redirection: `cmd > file` — child writes to fd 1 which was
 *    dup2'd to an O_CREAT|O_WRONLY file, parent reopens and verifies. */
static void test_redirect(void) {
    putstr(1, "TEST: file redirect (>file)... ");
    pid_t pid = fork();
    if (pid < 0) { putstr(1, "FAIL(fork)\n"); return; }

    if (pid == 0) {
        int fd = sys_open("/rdtest.txt", O_WRONLY | O_CREAT);
        if (fd < 0) { putstr(1, "FAIL(open)\n"); exit(1); }
        if (sys_dup2(fd, 1) != 1) { putstr(1, "FAIL(dup2)\n"); exit(1); }
        sys_close(fd);
        write(1, "REDIR-OK", 8);
        exit(0);
    }

    int st; waitpid(pid, &st, 0);
    int fd = sys_open("/rdtest.txt", 0); /* O_RDONLY */
    if (fd < 0) { putstr(1, "FAIL(reopen)\n"); return; }
    char buf[16];
    int n = sys_read(fd, buf, sizeof(buf));
    sys_close(fd);
    if (n != 8 || my_cmp(buf, "REDIR-OK", 8)) {
        putstr(1, "FAIL(n=");
        putdec(1, n);
        putstr(1, ")\n");
    } else {
        putstr(1, "OK\n");
    }
}

void _start(void) {
    putstr(1, "PIPETEST START\n");
    test_blocking_read();
    test_blocking_write();
    test_eof();
    test_dup2_pipeline();
    test_redirect();
    putstr(1, "PIPETEST DONE\n");
    exit(0);
}

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <pty.h>
#include <poll.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "pty ABI FAIL line %d: %s errno=%d\n", __LINE__, #x, errno); return 1; } } while (0)

static int interactive_bash(void) {
    int master;
    pid_t child = forkpty(&master, NULL, NULL, NULL);
    CHECK(child >= 0);
    if (!child) {
        execl("/bin/bash", "bash", "--noprofile", "--norc", "-i", (char *)NULL);
        _exit(127);
    }
    /* The expected expansion never occurs in the command echo. */
    const char command[] = "echo tty-$((6*7)) > /dev/tty; exit 0\r";
    CHECK(write(master, command, sizeof(command) - 1) == sizeof(command) - 1);
    char output[4096] = {0};
    size_t used = 0;
    struct pollfd fd = {master, POLLIN, 0};
    while (used < sizeof(output) - 1) {
        CHECK(poll(&fd, 1, 30000) == 1);
        ssize_t n = read(master, output + used, sizeof(output) - 1 - used);
        if (n <= 0) break;
        used += n;
    }
    close(master);
    int status;
    CHECK(waitpid(child, &status, 0) == child && status == 0);
    if (!strstr(output, "tty-42\r\n")) {
        fprintf(stderr, "unexpected Bash output: %s\n", output);
        return 1;
    }
    return 0;
}

int main(void) {
    char exe[256] = {0};
    CHECK(readlink("/proc/self/exe", exe, sizeof(exe)) > 0 && strstr(exe, "pty-abi") != NULL);
    char *resolved = realpath("/proc/self/exe", NULL);
    CHECK(resolved && !strcmp(resolved, exe));
    free(resolved);
    int libc_master, libc_slave;
    CHECK(openpty(&libc_master, &libc_slave, NULL, NULL, NULL) == 0);
    close(libc_slave);
    close(libc_master);
    int master = open("/dev/ptmx", O_RDWR | O_CLOEXEC | O_NONBLOCK);
    CHECK(master >= 0);
    unsigned number = ~0u;
    CHECK(ioctl(master, TIOCGPTN, &number) == 0 && number < 16);
    char path[32];
    snprintf(path, sizeof(path), "/dev/pts/%u", number);
    int locked = 0;
    CHECK(ioctl(master, TIOCGPTLCK, &locked) == 0 && locked == 1);
    errno = 0;
    CHECK(open(path, O_RDWR | O_CLOEXEC) < 0 && errno == EIO);
    locked = 0;
    CHECK(ioctl(master, TIOCSPTLCK, &locked) == 0);
    int slave = open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
    CHECK(slave >= 0);
    char tty_path[64];
    CHECK(ttyname_r(slave, tty_path, sizeof tty_path) == 0 && !strcmp(tty_path, path));

    struct winsize size = {.ws_row = 42, .ws_col = 132, .ws_xpixel = 1024, .ws_ypixel = 768}, got = {0};
    CHECK(ioctl(slave, TIOCSWINSZ, &size) == 0);
    CHECK(ioctl(master, TIOCGWINSZ, &got) == 0 && !memcmp(&size, &got, sizeof(size)));
    struct termios before, changed, after;
    CHECK(tcgetattr(slave, &before) == 0);
    changed = before;
    changed.c_lflag &= ~ECHO;
    CHECK(tcsetattr(slave, TCSANOW, &changed) == 0);
    CHECK(tcgetattr(master, &after) == 0 && after.c_lflag == changed.c_lflag);

    struct pollfd ready = {slave, POLLIN, 0};
    CHECK(write(master, "inpx", 4) == 4);
    CHECK(poll(&ready, 1, 0) == 0);
    CHECK(write(master, "\177ut\r", 4) == 4);
    CHECK(poll(&ready, 1, 0) == 1 && ready.revents == POLLIN);
    int pending = 0;
    CHECK(ioctl(slave, FIONREAD, &pending) == 0 && pending == 6);
    char buf[16] = {0};
    CHECK(read(slave, buf, sizeof(buf)) == 6 && !memcmp(buf, "input\n", 6));
    CHECK(write(slave, "output\n", 7) == 7);
    memset(buf, 0, sizeof(buf));
    CHECK(read(master, buf, sizeof(buf)) == 8 && !memcmp(buf, "output\r\n", 8));
    cfmakeraw(&changed);
    CHECK(tcsetattr(slave, TCSANOW, &changed) == 0);
    CHECK(write(master, "\003\r", 2) == 2);
    CHECK(read(slave, buf, sizeof(buf)) == 2 && !memcmp(buf, "\003\r", 2));
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        close(master);
        CHECK(setsid() == getpid());
        CHECK(ioctl(slave, TIOCSCTTY, 0) == 0);
        int tty = open("/dev/tty", O_RDWR);
        CHECK(tty >= 0 && tcgetpgrp(tty) == getpgrp());
        CHECK(write(tty, "child", 5) == 5);
        _exit(0);
    }
    close(slave);
    int status;
    CHECK(waitpid(child, &status, 0) == child && status == 0);
    CHECK(read(master, buf, sizeof(buf)) == 5 && !memcmp(buf, "child", 5));
    ready.fd = master;
    CHECK(poll(&ready, 1, 0) == 1 && (ready.revents & POLLHUP));
    close(master);
    CHECK(interactive_bash() == 0);
    puts("PTY ABI PASS allocation, lock, termios, winsize and bidirectional I/O");
    return 0;
}

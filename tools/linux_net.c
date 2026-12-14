/* Built with Linux i386 glibc headers only. Runs inside the test image. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    dprintf(2, "linux_net line %d errno %d\n", __LINE__, errno); return 1; \
} } while (0)

static struct sockaddr_in local(void) {
    return (struct sockaddr_in){.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
}

static int packets(void) {
    unsigned args[3] = {AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0};
    int fd = syscall(SYS_socketcall, 1, args);
    CHECK(fd >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC);
    CHECK(syscall(SYS_socketcall, 1, 1) < 0 && errno == EFAULT);
    struct sockaddr_in addr = local(), peer = {0};
    socklen_t n = sizeof(addr);
    CHECK(!bind(fd, (void *)&addr, n) && !getsockname(fd, (void *)&addr, &n));
    CHECK(n == sizeof(addr) && addr.sin_port != 0);
    int other = syscall(SYS_socket, AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, IPPROTO_UDP);
    CHECK(other >= 0 && (fcntl(other, F_GETFL) & O_NONBLOCK));
    CHECK(bind(other, (void *)&addr, n) < 0 && errno == EADDRINUSE);
    char buf[16];
    CHECK(recv(other, buf, sizeof(buf), 0) < 0 && errno == EAGAIN);
    CHECK(syscall(SYS_sendto, other, "linux", 5, 0, &addr, n) == 5);
    CHECK(recv(fd, buf, 2, MSG_PEEK | MSG_TRUNC) == 5 && !memcmp(buf, "li", 2));
    CHECK(syscall(SYS_recvfrom, fd, buf, 5, 0, &peer, 1) < 0 && errno == EFAULT);
    CHECK(syscall(SYS_recvfrom, fd, buf, 5, 0, &peer, &n) == 5 && !memcmp(buf, "linux", 5));
    CHECK(peer.sin_addr.s_addr == addr.sin_addr.s_addr && peer.sin_port);
    CHECK(!connect(other, (void *)&addr, n) && !send(other, "", 0, 0));
    CHECK(!recv(fd, buf, sizeof(buf), 0));
    struct timeval tv = {0, 30000};
    CHECK(!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)));
    CHECK(read(fd, buf, 1) < 0 && errno == EAGAIN);
    CHECK(close(fd) == 0 && close(other) == 0);
    return 0;
}

static int streams(void) {
    struct sockaddr_in addr = local(), peer;
    socklen_t n = sizeof(addr);
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(listener >= 0 && !bind(listener, (void *)&addr, n));
    CHECK(!getsockname(listener, (void *)&addr, &n) && !listen(listener, 2));
    pid_t child = fork();
    CHECK(child >= 0);
    char buf[6000];
    if (!child) {
        CHECK(!close(listener));
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        CHECK(fd >= 0 && !connect(fd, (void *)&addr, n));
        for (unsigned i = 0; i < sizeof(buf); i++) buf[i] = (char)i;
        for (unsigned i = 0; i < sizeof(buf);) {
            int sent = write(fd, buf + i, sizeof(buf) - i);
            CHECK(sent > 0);
            i += sent;
        }
        CHECK(!shutdown(fd, SHUT_WR));
        CHECK(read(fd, buf, 8) == 2 && !memcmp(buf, "OK", 2));
        CHECK(!read(fd, buf, 8) && !close(fd));
        _exit(0);
    }
    int fd = accept4(listener, (void *)&peer, &n, SOCK_CLOEXEC);
    CHECK(fd >= 0 && !close(listener) && peer.sin_port);
    CHECK(!getpeername(fd, (void *)&peer, &n) && peer.sin_addr.s_addr == addr.sin_addr.s_addr);
    int copy = dup(fd);
    CHECK(copy >= 0 && !close(fd));
    unsigned total = 0;
    for (;;) {
        int got = recv(copy, buf, 599, 0);
        CHECK(got >= 0);
        if (!got) break;
        for (int i = 0; i < got; i++) CHECK(buf[i] == (char)(total + i));
        total += got;
    }
    CHECK(total == sizeof(buf) && send(copy, "OK", 2, MSG_NOSIGNAL) == 2 && !close(copy));
    int status;
    CHECK(waitpid(child, &status, 0) == child && status == 0);
    fd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(fd >= 0 && connect(fd, (void *)&addr, n) < 0 && errno == ECONNREFUSED);
    CHECK(!close(fd));
    return 0;
}

int main(void) {
    CHECK(!packets());
    CHECK(!streams());
    puts("Linux sockets OK");
    return 0;
}

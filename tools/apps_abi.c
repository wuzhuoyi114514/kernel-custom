/* Linux application contracts exercised on a disposable Stage4 disk. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "apps ABI FAIL line %d: %s (errno %d)\n", __LINE__, #expr, errno); \
    return 1; } } while (0)

static int files(void) {
    CHECK(fsync(-1) == -1 && errno == EBADF);
    CHECK(fdatasync(-1) == -1 && errno == EBADF);
    int fd = open("app-test", O_CREAT | O_EXCL | O_RDWR, 0600);
    CHECK(fd >= 0);
    /* Cover partial blocks and both levels of indirection with a sparse file. */
    for (int i = 0; i < 3; i++) {
        int pos = (int[]){0, 13000, 300000}[i];
        CHECK(pwrite(fd, "xy", 2, pos) == 2);
    }
    char buf[4];
    for (int i = 2; i >= 0; i--) {
        int pos = (int[]){0, 13000, 300000}[i];
        CHECK(!ftruncate(fd, pos + 1) && !ftruncate(fd, 310000));
        CHECK(pread(fd, buf, 2, pos) == 2 && buf[0] == 'x' && !buf[1]);
        CHECK(pread(fd, buf, 1, 300001) == 1 && !buf[0]);
    }
    CHECK(!ftruncate(fd, 8192));
    char *a = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(a != MAP_FAILED);
    int ro = open("app-test", O_RDONLY);
    CHECK(ro >= 0 && mmap(NULL, 4096, PROT_WRITE, MAP_SHARED, ro, 0) == MAP_FAILED && errno == EACCES);
    char *b = mmap(NULL, 4096, PROT_READ, MAP_SHARED, ro, 4096);
    CHECK(b != MAP_FAILED && !close(ro));
    a[4096] = 'A';
    CHECK(b[0] == 'A' && pread(fd, buf, 1, 4096) == 1 && buf[0] == 'A');
    CHECK(pwrite(fd, "B", 1, 4097) == 1 && b[1] == 'B');
    CHECK(ftruncate(fd, 512) == -1 && errno == EBUSY);
    CHECK(!munmap(a, 4096));
    struct flock lock = {.l_type = F_WRLCK, .l_start = 20, .l_len = 10};
    CHECK(!fcntl(fd, F_SETLK, &lock));
    lock.l_type = F_UNLCK; lock.l_start = 24; lock.l_len = 2;
    CHECK(!fcntl(fd, F_SETLK, &lock));
    int ev = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    struct pollfd pollfd = {ev, POLLIN, 0};
    CHECK(ev >= 0 && poll(&pollfd, 1, 0) == 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        lock.l_type = F_WRLCK;
        CHECK(!fcntl(fd, F_SETLK, &lock));
        lock.l_start = 26;
        CHECK(fcntl(fd, F_SETLK, &lock) == -1 && errno == EAGAIN);
        CHECK(!fcntl(fd, F_GETLK, &lock) && lock.l_pid == getppid() && lock.l_start == 26);
        a[4098] = 'C';
        CHECK(!eventfd_write(ev, 3));
        CHECK(!fcntl(fd, F_SETLKW, &lock));
        _exit(0);
    }
    CHECK(poll(&pollfd, 1, 5000) == 1);
    eventfd_t value;
    CHECK(!eventfd_read(ev, &value) && value == 3 && poll(&pollfd, 1, 0) == 0);
    CHECK(!close(ev) && !fdatasync(fd) && !close(fd));
    int status;
    CHECK(waitpid(pid, &status, 0) == pid && status == 0);
    CHECK(!memcmp(b, "ABC", 3));
    a[4099] = 'D';
    CHECK(!msync(a + 4096, 4096, MS_SYNC));
    CHECK(!munmap(a + 4096, 4096) && !munmap(b, 4096));
    fd = open("app-test", O_RDONLY);
    CHECK(fd >= 0 && pread(fd, buf, 4, 4096) == 4 && !memcmp(buf, "ABCD", 4));
    CHECK(!close(fd) && !unlink("app-test"));
    return 0;
}

static int datagrams(void) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0), type = 0;
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof type;
    CHECK(fd >= 0 && !getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) && type == SOCK_DGRAM);
    CHECK(!bind(fd, (void *)&addr, sizeof addr));
    len = sizeof addr;
    CHECK(!getsockname(fd, (void *)&addr, &len) && addr.sin_port && len == sizeof addr);
    struct pollfd p = {fd, POLLIN, 0};
    CHECK(!poll(&p, 1, 0));
    CHECK(sendto(fd, "udp", 3, 0, (void *)&addr, len) == 3);
    CHECK(poll(&p, 1, 3000) == 1);
    struct sockaddr_in src = {0};
    char data[4];
    CHECK(recvfrom(fd, data, sizeof data, 0, (void *)&src, &len) == 3);
    CHECK(src.sin_port == addr.sin_port && src.sin_addr.s_addr == addr.sin_addr.s_addr);
    CHECK(!memcmp(data, "udp", 3) && !poll(&p, 1, 0));
    CHECK(!close(fd));
    return 0;
}

int main(void) {
    if (files() || datagrams()) return 1;
    puts("apps ABI PASS");
    return 0;
}

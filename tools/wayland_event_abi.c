#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdint.h>
#include <sys/epoll.h>
#include <sys/file.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <unistd.h>
#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "ABI FAIL line %d: %s (errno %d)\n", __LINE__, #expr, errno); \
    return 1; } } while (0)
int main(void) {
    int a = open("wl-test.lock", O_CREAT | O_EXCL | O_RDWR, 0600);
    int b = open("wl-test.lock", O_RDONLY), copy = dup(a);
    CHECK(a >= 0 && b >= 0 && copy >= 0);
    CHECK(!flock(a, LOCK_EX | LOCK_NB) && !close(a));
    CHECK(flock(b, LOCK_SH | LOCK_NB) == -1 && errno == EAGAIN);
    CHECK(!close(copy) && !flock(b, LOCK_EX | LOCK_NB) && !flock(b, LOCK_UN));
    CHECK(!close(b) && !unlink("wl-test.lock"));
    int ep = epoll_create1(EPOLL_CLOEXEC);
    int fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    struct epoll_event ev = {.events = EPOLLIN | EPOLLET, .data.fd = fd}, out;
    CHECK(fd >= 0 && ep >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC);
    CHECK(!epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev));
    struct itimerspec ts = {0}, old;
    uint64_t count;
    CHECK(read(fd, &count, 8) == -1 && errno == EAGAIN);
    CHECK(!clock_gettime(CLOCK_MONOTONIC, &ts.it_value));
    ts.it_value.tv_nsec += 20000000;
    ts.it_value.tv_sec += ts.it_value.tv_nsec / 1000000000;
    ts.it_value.tv_nsec %= 1000000000;
    CHECK(!timerfd_settime(fd, TFD_TIMER_ABSTIME, &ts, &old));
    CHECK(!old.it_value.tv_sec && !old.it_value.tv_nsec);
    CHECK(epoll_wait(ep, &out, 1, 1000) == 1 && out.data.fd == fd);
    CHECK(read(fd, &count, 8) == 8 && count == 1);
    CHECK(!timerfd_gettime(fd, &old) && !old.it_value.tv_sec && !old.it_value.tv_nsec);
    ts.it_interval = ts.it_value = (struct timespec){0, 10000000};
    CHECK(!timerfd_settime(fd, 0, &ts, NULL));
    CHECK(epoll_wait(ep, &out, 1, 1000) == 1 && out.data.fd == fd);
    CHECK(read(fd, &count, 8) == 8 && count >= 1);
    CHECK(!timerfd_settime(fd, 0, &(struct itimerspec){0}, NULL));
    CHECK(!close(fd));
    sigset_t mask, saved;
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR1);
    CHECK(!sigprocmask(SIG_BLOCK, &mask, &saved));
    fd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    ev.data.fd = fd;
    CHECK(fd >= 0 && !epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev));
    struct signalfd_siginfo info;
    CHECK(read(fd, &info, sizeof(info)) == -1 && errno == EAGAIN);
    CHECK(!kill(getpid(), SIGUSR1));
    CHECK(epoll_wait(ep, &out, 1, 1000) == 1 && out.data.fd == fd);
    CHECK(read(fd, &info, sizeof(info)) == sizeof(info) && info.ssi_signo == SIGUSR1 && info.ssi_pid == (unsigned)getpid());
    CHECK(!epoll_wait(ep, &out, 1, 0));
    CHECK(!close(fd) && !close(ep) && !sigprocmask(SIG_SETMASK, &saved, NULL));
    puts("Wayland ABI PASS");
    return 0;
}

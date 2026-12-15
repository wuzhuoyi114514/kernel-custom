/* This is a normal dynamically linked Linux executable. No native OS headers. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            dprintf(2, "stage3 FAIL line %d (%s) errno %d\n", __LINE__, #x, errno);                \
            _exit(1);                                                                              \
        }                                                                                          \
    } while (0)
static volatile sig_atomic_t handled, onstack;
static char alternate[32768];
static void handler(int sig, siginfo_t *info, void *ctx) {
    char byte;
    if (info && ctx && info->si_signo == sig) handled = sig;
    onstack = (uintptr_t)&byte - (uintptr_t)alternate < sizeof(alternate);
}
static volatile unsigned char *guard;
static void recover(int sig, siginfo_t *info, void *ctx) {
    if (sig != SIGSEGV || !ctx || info->si_addr != guard ||
        mprotect((void *)guard, 4096, PROT_READ | PROT_WRITE))
        _exit(10);
    handled = SIGSEGV;
}
static void signals(void) {
    stack_t ss = {.ss_sp = alternate, .ss_size = sizeof(alternate)};
    CHECK(sigaltstack(&ss, NULL) == 0);
    struct sigaction act = {.sa_sigaction = handler, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    CHECK(sigaction(SIGUSR1, &act, NULL) == 0);
    sigset_t mask, old, pending;
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR1);
    CHECK(!sigprocmask(SIG_BLOCK, &mask, &old));
    CHECK(!raise(SIGUSR1) && !handled);
    CHECK(!sigpending(&pending) && sigismember(&pending, SIGUSR1));
    CHECK(!sigprocmask(SIG_SETMASK, &old, NULL));
    CHECK(handled == SIGUSR1 && onstack);
    CHECK(!kill(getpid(), SIGUSR1));
    CHECK(signal(SIGPIPE, SIG_IGN) != SIG_ERR);
    int pipefd[2];
    CHECK(!pipe(pipefd));
    close(pipefd[0]);
    CHECK(write(pipefd[1], "x", 1) == -1 && errno == EPIPE);
    close(pipefd[1]);
    int status, pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        raise(SIGTERM);
        _exit(42);
    }
    CHECK(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);
    act.sa_sigaction = recover;
    CHECK(!sigaction(SIGSEGV, &act, NULL));
    guard = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(guard != MAP_FAILED);
    *guard = 17;
    CHECK(!mprotect((void *)guard, 4096, PROT_NONE));
    CHECK(*guard == 17 && handled == SIGSEGV);
    CHECK(!munmap((void *)guard, 4096));
    puts("signals: mask, pending, altstack, sigreturn, ignore, wait status, SIGSEGV recovery OK");
}
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static _Thread_local int tls = 37;
static int counter, started, go;
static atomic_int word, waiting;
static void *worker(void *arg) {
    CHECK(tls == 37);
    tls = (int)(intptr_t)arg;
    CHECK(!pthread_mutex_lock(&lock));
    started++;
    CHECK(!pthread_cond_broadcast(&cond));
    while (!go)
        CHECK(!pthread_cond_wait(&cond, &lock));
    CHECK(!pthread_mutex_unlock(&lock));
    for (int i = 0; i < 500; i++) {
        CHECK(!pthread_mutex_lock(&lock));
        counter++;
        CHECK(!pthread_mutex_unlock(&lock));
    }
    return (void *)(intptr_t)tls;
}
static void *waiter(void *arg) {
    (void)arg;
    atomic_store(&waiting, 1);
    CHECK(!syscall(SYS_futex, &word, FUTEX_WAIT_PRIVATE, 0, NULL, NULL, 0));
    return NULL;
}
static pthread_mutex_t robust;
static void *leave_locked(void *arg) {
    CHECK(!pthread_mutex_lock(&robust));
    return arg;
}
static void threads(void) {
    pthread_t id[4];
    for (int i = 0; i < 4; i++)
        CHECK(!pthread_create(&id[i], NULL, worker, (void *)(intptr_t)(i + 1)));
    CHECK(!pthread_mutex_lock(&lock));
    while (started < 4)
        CHECK(!pthread_cond_wait(&cond, &lock));
    go = 1;
    CHECK(!pthread_cond_broadcast(&cond));
    CHECK(!pthread_mutex_unlock(&lock));
    for (int i = 0; i < 4; i++) {
        void *result = NULL;
        CHECK(!pthread_join(id[i], &result) && (intptr_t)result == i + 1);
    }
    CHECK(tls == 37 && counter == 2000);
    CHECK(!pthread_create(&id[0], NULL, waiter, NULL));
    while (!atomic_load(&waiting))
        sched_yield();
    long ret;
    do {
        ret = syscall(SYS_futex, &word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
        sched_yield();
    } while (ret == 0);
    CHECK(ret == 1 && !pthread_join(id[0], NULL));
    CHECK(syscall(SYS_futex, &word, FUTEX_WAIT_PRIVATE, 1, NULL, NULL, 0) == -1 && errno == EAGAIN);
    struct timespec timeout = {0, 15000000};
    CHECK(syscall(SYS_futex, &word, FUTEX_WAIT_PRIVATE, 0, &timeout, NULL, 0) == -1 &&
          errno == ETIMEDOUT);
    pthread_mutexattr_t attr;
    CHECK(!pthread_mutexattr_init(&attr));
    CHECK(!pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST));
    CHECK(!pthread_mutex_init(&robust, &attr));
    CHECK(!pthread_create(&id[0], NULL, leave_locked, NULL));
    CHECK(!pthread_join(id[0], NULL));
    CHECK(pthread_mutex_trylock(&robust) == EOWNERDEAD);
    CHECK(!pthread_mutex_consistent(&robust) && !pthread_mutex_unlock(&robust));
    CHECK(!pthread_mutex_destroy(&robust) && !pthread_mutexattr_destroy(&attr));
    puts("pthread: TLS, mutex, condition, join, robust exit, futex wake and timeout OK");
}
static int writer_fd;
static void *writer(void *arg) {
    usleep(30000);
    if (arg)
        CHECK(!pthread_kill(*(pthread_t *)arg, SIGUSR1));
    else
        CHECK(write(writer_fd, "z", 1) == 1);
    return NULL;
}
static void events(void) {
    int fds[2];
    CHECK(!pipe2(fds, O_CLOEXEC | O_NONBLOCK));
    int fd = fds[0];
    writer_fd = fds[1];
    CHECK(fcntl(fd, F_GETFD) == FD_CLOEXEC);
    char ch;
    CHECK(read(fd, &ch, 1) == -1 && errno == EAGAIN);
    struct pollfd pfd = {fd, POLLIN, 0};
    CHECK(poll(&pfd, 1, 10) == 0 && !pfd.revents);
    int ep = epoll_create1(EPOLL_CLOEXEC);
    CHECK(ep >= 0);
    struct epoll_event ev = {.events = EPOLLIN | EPOLLONESHOT, .data.u64 = 0x123456789abcdef0UL},
                       out;
    CHECK(!epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev));
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) == -1 && errno == EEXIST);
    CHECK(epoll_wait(ep, &out, 1, 10) == 0);
    pthread_t tid, main_thread = pthread_self();
    CHECK(!pthread_create(&tid, NULL, writer, &main_thread));
    handled = 0;
    CHECK(poll(&pfd, 1, 1000) == -1 && errno == EINTR && handled == SIGUSR1);
    CHECK(!pthread_join(tid, NULL));
    CHECK(!pthread_create(&tid, NULL, writer, NULL));
    CHECK(epoll_wait(ep, &out, 1, 1000) == 1 && out.events == EPOLLIN &&
          out.data.u64 == ev.data.u64);
    CHECK(!pthread_join(tid, NULL));
    CHECK(epoll_wait(ep, &out, 1, 0) == 0);
    ev.events = EPOLLIN | EPOLLET;
    CHECK(!epoll_ctl(ep, EPOLL_CTL_MOD, fd, &ev));
    CHECK(epoll_wait(ep, &out, 1, 0) == 1 && epoll_wait(ep, &out, 1, 0) == 0);
    CHECK(poll(&pfd, 1, 0) == 1 && pfd.revents == POLLIN);
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval tv = {0, 10000};
    CHECK(select(fd + 1, &set, NULL, NULL, &tv) == 1 && FD_ISSET(fd, &set));
    CHECK(read(fd, &ch, 1) == 1 && ch == 'z');
    FD_ZERO(&set);
    FD_SET(fd, &set);
    tv = (struct timeval){0, 20000};
    CHECK(select(fd + 1, &set, NULL, NULL, &tv) == 0 && !FD_ISSET(fd, &set));
    CHECK(write(writer_fd, "x", 1) == 1 && epoll_wait(ep, &out, 1, 0) == 1);
    CHECK(read(fd, &ch, 1) == 1 && ch == 'x');
    close(writer_fd);
    CHECK(epoll_wait(ep, &out, 1, 100) == 1 && out.events & EPOLLHUP);
    CHECK(!epoll_ctl(ep, EPOLL_CTL_DEL, fd, NULL));
    close(fd);
    close(ep);
    CHECK(poll(&pfd, 1, 0) == 1 && pfd.revents == POLLNVAL);
    puts("events: poll, select, epoll, EINTR, timeout, edge, oneshot, HUP OK");
}
int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    CHECK(argc > 0 && argv[0] && getenv("PATH"));
    CHECK(getauxval(AT_PAGESZ) == 4096 && getauxval(AT_PHDR) && getauxval(AT_ENTRY) &&
          getauxval(AT_BASE));
    int fd = open("/proc/self/exe", O_RDONLY);
    CHECK(fd >= 0);
    unsigned char *p = mmap(NULL, 8192, PROT_READ, MAP_PRIVATE, fd, 0);
    CHECK(p != MAP_FAILED);
    close(fd);
    CHECK(!memcmp(p, "\177ELF\2", 5));
    CHECK(!mprotect(p, 4096, PROT_READ | PROT_WRITE));
    p[1] = 'X';
    CHECK(mmap(p + 4096, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1,
               0) == p + 4096);
    CHECK(!p[4096] && !munmap(p, 8192));
    puts("ELF64: auxv, interpreter, private file mapping and mprotect OK");
    signals();
    threads();
    events();
    puts("stage3 PASS");
    return 0;
}

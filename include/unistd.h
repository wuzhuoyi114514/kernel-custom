#ifndef _UNISTD_H
#define _UNISTD_H

#include <stddef.h>
#include <syscall.h>
#ifdef __x86_64__
#include <time.h>
#endif

#ifndef __pid_t_defined
#define __pid_t_defined
typedef int pid_t;
#endif
typedef int ssize_t;

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

static inline ssize_t write(int fd, const void *buf, size_t count) {
    return sys_write(fd, buf, (uint32_t)count);
}

static inline ssize_t read(int fd, void *buf, size_t count) {
    return sys_read(fd, buf, (uint32_t)count);
}

static inline int close(int fd) {
    return sys_close(fd);
}

static inline int dup2(int oldfd, int newfd) {
    return sys_dup2(oldfd, newfd);
}

static inline int pipe(int pipefd[2]) {
    return sys_pipe(pipefd);
}

static inline pid_t fork(void) {
    return sys_fork();
}

static inline int execve(const char *path, char *const argv[], char *const envp[]) {
    return sys_execve(path, argv, envp);
}

static inline pid_t waitpid(pid_t pid, int *status, int options) {
    return sys_waitpid(pid, status, options);
}

static inline pid_t getpid(void) {
    return sys_getpid();
}

static inline pid_t getppid(void) {
    return sys_getppid();
}

static inline int chdir(const char *path) {
    return sys_chdir(path);
}

static inline char *getcwd(char *buf, size_t size) {
    int ret = sys_getcwd(buf, (uint32_t)size);
    if (ret < 0) return NULL;
    return buf;
}

static inline void *sbrk(intptr_t increment) {
    intptr_t current = sys_brk(NULL);
    if (increment && sys_brk((void *)((uintptr_t)current + increment)) < 0)
        return (void *)-1;
    return (void *)current;
}

static inline unsigned int sleep(unsigned int seconds) {
#ifdef __x86_64__
    struct timespec request = {seconds, 0};
    return nanosleep(&request, NULL) ? seconds : 0;
#else
    (void)seconds;
    return 0;
#endif
}

static inline pid_t getpgid(pid_t pid) {
    (void)pid;
    return 0;
}

static inline int access(const char *pathname, int mode) {
    return sys_access(pathname, mode);
}

#endif

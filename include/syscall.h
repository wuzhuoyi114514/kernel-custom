#ifndef SYSCALL_H
#define SYSCALL_H

#include <stddef.h>
#include <stdint.h>
#include <dirent.h>
#include <sys/stat.h>
#include <mouse.h>

struct sockaddr;
struct timespec;

#define SYS_WRITE 1u
#define SYS_CLEAR 2u
#define SYS_EXIT  3u
#define SYS_READ  4u
#define SYS_READ_RAW 5u
#define SYS_YIELD   6u
#define SYS_EXEC    7u

static inline int sys_read_raw(void) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_READ_RAW)
        : "memory"
    );
    return ret;
}

static inline int sys_write(int fd, const void *buf, uint32_t len) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_WRITE), "b"(fd), "c"(buf), "d"(len)
        : "memory"
    );
    return ret;
}

static inline int sys_clear(void) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_CLEAR)
        : "memory"
    );
    return ret;
}

static inline void sys_exit(int status) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_EXIT), "b"(status)
        : "memory"
    );
    for (;;) {
        __asm__ __volatile__("hlt");
    }
}

static inline void sys_yield(void) {
    int result;
    __asm__ volatile("int $0x80" : "=a"(result) : "a"(SYS_YIELD) : "memory");
}

static inline int sys_read(int fd, void *buf, uint32_t len) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_READ), "b"(fd), "c"(buf), "d"(len)
        : "memory"
    );
    return ret;
}

/* Load and run an ELF program synchronously. The caller is blocked until
   the spawned child exits; the return value is the child's exit status, or
   -1 if the program could not be loaded. */
static inline int sys_exec(const char *filepath) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_EXEC), "b"(filepath)
        : "memory"
    );
    return ret;
}

/* ---- Window System Syscalls ---- */

#define SYS_WM_CREATE   8
#define SYS_WM_DESTROY  9
#define SYS_WM_FILL     10
#define SYS_WM_PUTS     11
#define SYS_WM_READKEY  12
#define SYS_WM_REFRESH  13
#define SYS_WM_RECT     14

struct wm_create_args {
    int x, y, w, h;
    const char *title;
};

struct wm_puts_args {
    int win_id;
    int x, y;
    const char *text;
    uint32_t fg, bg;
};

struct wm_rect_args {
    int win_id;
    int x, y, w, h;
    uint32_t color;
};

static inline int sys_wm_create(struct wm_create_args *args) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_WM_CREATE), "b"(args)
        : "memory"
    );
    return ret;
}

static inline void sys_wm_destroy(int id) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_WM_DESTROY), "b"(id)
        : "memory"
    );
}

static inline void sys_wm_fill(int id, uint32_t color) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_WM_FILL), "b"(id), "c"(color)
        : "memory"
    );
}

static inline void sys_wm_puts(struct wm_puts_args *args) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_WM_PUTS), "b"(args)
        : "memory"
    );
}

static inline void sys_wm_rect(struct wm_rect_args *args) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_WM_RECT), "b"(args)
        : "memory"
    );
}

static inline int sys_wm_readkey(int id) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_WM_READKEY), "b"(id)
        : "memory"
    );
    return ret;
}

static inline void sys_wm_refresh(void) {
    __asm__ __volatile__(
        "int $0x80"
        :
        : "a"(SYS_WM_REFRESH)
        : "memory"
    );
}

/* ---- Mouse Syscalls ---- */

#define SYS_MOUSE_READ  15

static inline int sys_mouse_read(struct mouse_event *ev) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_MOUSE_READ), "b"(ev)
        : "memory"
    );
    return ret;
}

/* ---- File Descriptor / Process Syscalls ---- */

#define SYS_OPEN        16
#define SYS_CLOSE       17
#define SYS_GETDENTS    18
#define SYS_STAT        19
#define SYS_GETPPID     20
#define SYS_GETPID      21
#define SYS_GETCWD      22
#define SYS_CHDIR       23
#define SYS_DUP2        24
#define SYS_BRK         25
#define SYS_PIPE        26
#define SYS_ACCESS      27
#define SYS_KILL        28
#define SYS_SIGNAL      29
#define SYS_FB_GET      30
#define SYS_SOCKET      31
#define SYS_BIND        32
#define SYS_LISTEN      33
#define SYS_ACCEPT      34
#define SYS_CONNECT     35
#define SYS_MMAP        36
#define SYS_MUNMAP      37
#define SYS_CLOCK_GETTIME 38
#define SYS_NANOSLEEP   39
#define SYS_WAITPID     40
#define SYS_FORK        41
#define SYS_EXECVE      42
#define SYS_LSEEK       43
#define SYS_SIGRETURN   44
#define SYS_MKDIR       45
#define SYS_ISATTY      46
#define SYS_TTY_INTERRUPT 47
#define SYS_POWER       48
#define SYS_WM_INFO     49
#define SYS_WM_BLIT     50
#define SYS_WM_EVENT    51
#define SYS_MEMFD_CREATE 52
#define SYS_SEND_FD      53
#define SYS_RECV_FD      54
#define SYS_SOCKETCALL   55
#define SYS_UNLINK       56
#define SYS_RMDIR        57
#define SYS_RENAME       58
#define SYS_TOUCH        59
#define SYS_SYNC         60
#define SYS_TTY_MOVE     61

static inline int sys_tty_move(unsigned col, unsigned row) {
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(SYS_TTY_MOVE), "b"(col), "c"(row) : "memory");
    return ret;
}

static inline int sys_unlink(const char *path) {
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(SYS_UNLINK), "b"(path) : "memory");
    return ret;
}

static inline int sys_rmdir(const char *path) {
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(SYS_RMDIR), "b"(path) : "memory");
    return ret;
}

static inline int sys_rename(const char *old, const char *path) {
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(SYS_RENAME), "b"(old), "c"(path) : "memory");
    return ret;
}

static inline int sys_touch(const char *path, int create) {
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(SYS_TOUCH), "b"(path), "c"(create) : "memory");
    return ret;
}

static inline int sys_sync(void) {
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(SYS_SYNC) : "memory");
    return ret;
}

static inline int sys_socketcall(unsigned op, const uintptr_t *args) {
    int result;
    __asm__ volatile("int $0x80" : "=a"(result) : "a"(SYS_SOCKETCALL), "b"(op), "c"(args) : "memory");
    return result;
}

static inline int sys_memfd_create(uint32_t size) {
    int result;
    __asm__ volatile("int $0x80" : "=a"(result) : "a"(SYS_MEMFD_CREATE), "b"(size) : "memory");
    return result;
}

static inline int sys_send_fd(int socket, int fd) {
    int result;
    __asm__ volatile("int $0x80" : "=a"(result) : "a"(SYS_SEND_FD), "b"(socket), "c"(fd) : "memory");
    return result;
}

static inline int sys_recv_fd(int socket) {
    int result;
    __asm__ volatile("int $0x80" : "=a"(result) : "a"(SYS_RECV_FD), "b"(socket) : "memory");
    return result;
}

struct wm_info {
    int width, height;
    uint8_t font[95][8];
};

static inline int sys_wm_info(struct wm_info *info) {
    int result;
    __asm__ volatile("int $0x80" : "=a"(result) : "a"(SYS_WM_INFO), "b"(info) : "memory");
    return result;
}

static inline int sys_wm_blit(const uint32_t *pixels, int left, int top, int width, int height) {
    int result;
    __asm__ volatile("int $0x80" : "=a"(result) : "a"(SYS_WM_BLIT), "b"(pixels),
                     "c"(left), "d"(top), "S"(width), "D"(height) : "memory");
    return result;
}

static inline int sys_wm_event(struct mouse_event *event, int wait) {
    int result;
    __asm__ volatile("int $0x80" : "=a"(result) : "a"(SYS_WM_EVENT), "b"(event), "c"(wait) : "memory");
    return result;
}

#define POWER_OFF       1u
#define POWER_REBOOT    2u

static inline int sys_power(uint32_t action) {
    int result;
    __asm__ __volatile__("int $0x80" : "=a"(result) : "a"(SYS_POWER), "b"(action) : "memory");
    return result;
}

static inline int sys_tty_interrupt(void) {
    int result;
    __asm__ __volatile__("int $0x80" : "=a"(result) : "a"(SYS_TTY_INTERRUPT) : "memory");
    return result;
}

static inline int sys_isatty(int fd) {
    int result;
    __asm__ __volatile__("int $0x80" : "=a"(result) : "a"(SYS_ISATTY), "b"(fd) : "memory");
    return result;
}

static inline int sys_open(const char *pathname, uint32_t flags) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_OPEN), "b"(pathname), "c"(flags)
        : "memory"
    );
    return ret;
}

static inline int sys_close(int fd) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_CLOSE), "b"(fd)
        : "memory"
    );
    return ret;
}

static inline int sys_getdents(int fd, struct dirent *dirp, uint32_t count) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_GETDENTS), "b"(fd), "c"(dirp), "d"(count)
        : "memory"
    );
    return ret;
}

#ifndef __KERNEL__
static inline int getdents(int fd, struct dirent *dirp, uint32_t count) {
    return sys_getdents(fd, dirp, count);
}
#endif

static inline int sys_stat(const char *pathname, struct stat *statbuf) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_STAT), "b"(pathname), "c"(statbuf)
        : "memory"
    );
    return ret;
}

static inline int sys_lseek(int fd, uint32_t offset, int whence) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_LSEEK), "b"(fd), "c"(offset), "d"(whence)
        : "memory"
    );
    return ret;
}

static inline int sys_getppid(void) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_GETPPID)
        : "memory"
    );
    return ret;
}

static inline int sys_getpid(void) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_GETPID)
        : "memory"
    );
    return ret;
}

static inline int sys_getcwd(char *buf, uint32_t size) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_GETCWD), "b"(buf), "c"(size)
        : "memory"
    );
    return ret;
}

static inline int sys_chdir(const char *path) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_CHDIR), "b"(path)
        : "memory"
    );
    return ret;
}

static inline int sys_dup2(int oldfd, int newfd) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_DUP2), "b"(oldfd), "c"(newfd)
        : "memory"
    );
    return ret;
}

static inline intptr_t sys_brk(void *brk) {
    intptr_t ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_BRK), "b"(brk)
        : "memory"
    );
    return ret;
}

static inline int sys_pipe(int pipefd[2]) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_PIPE), "b"(pipefd)
        : "memory"
    );
    return ret;
}

static inline int sys_access(const char *pathname, int mode) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_ACCESS), "b"(pathname), "c"(mode)
        : "memory"
    );
    return ret;
}

static inline int sys_kill(int pid, int sig) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_KILL), "b"(pid), "c"(sig)
        : "memory"
    );
    return ret;
}

static inline int sys_signal(int signum, void *handler) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_SIGNAL), "b"(signum), "c"(handler)
        : "memory"
    );
    return ret;
}

struct fb_get_args {
    uint32_t *fb_addr;
    uint32_t *fb_w;
    uint32_t *fb_h;
};

static inline int sys_fb_get(uint32_t *fb_addr, uint32_t *fb_w, uint32_t *fb_h) {
    struct fb_get_args args = {fb_addr, fb_w, fb_h};
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_FB_GET), "b"(&args)
        : "memory"
    );
    return ret;
}

static inline int sys_socket(int domain, int type, int protocol) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_SOCKET), "b"(domain), "c"(type), "d"(protocol)
        : "memory"
    );
    return ret;
}

static inline int sys_bind(int sockfd, const struct sockaddr *addr, uint32_t addrlen) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_BIND), "b"(sockfd), "c"(addr), "d"(addrlen)
        : "memory"
    );
    return ret;
}

static inline int sys_listen(int sockfd, int backlog) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_LISTEN), "b"(sockfd), "c"(backlog)
        : "memory"
    );
    return ret;
}

static inline int sys_accept(int sockfd, struct sockaddr *addr, uint32_t *addrlen) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_ACCEPT), "b"(sockfd), "c"(addr), "d"(addrlen)
        : "memory"
    );
    return ret;
}

static inline int sys_connect(int sockfd, const struct sockaddr *addr, uint32_t addrlen) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_CONNECT), "b"(sockfd), "c"(addr), "d"(addrlen)
        : "memory"
    );
    return ret;
}

struct mmap_args {
    void *addr;
    uint32_t length;
    int prot;
    int flags;
    int fd;
    uint32_t offset;
};

static inline void *sys_mmap(void *addr, uint32_t length, int prot, int flags, int fd, uint32_t offset) {
    struct mmap_args args = {addr, length, prot, flags, fd, offset};
    uintptr_t ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_MMAP), "b"(&args)
        : "memory"
    );
    return (void *)ret;
}

static inline int sys_munmap(void *addr, size_t length) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_MUNMAP), "b"(addr), "c"(length)
        : "memory"
    );
    return ret;
}

static inline int sys_clock_gettime(int clk_id, struct timespec *tp) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_CLOCK_GETTIME), "b"(clk_id), "c"(tp)
        : "memory"
    );
    return ret;
}

static inline int sys_nanosleep(const struct timespec *req, struct timespec *rem) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_NANOSLEEP), "b"(req), "c"(rem)
        : "memory"
    );
    return ret;
}

static inline int sys_waitpid(int pid, int *status, int options) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_WAITPID), "b"(pid), "c"(status), "d"(options)
        : "memory"
    );
    return ret;
}

static inline int sys_fork(void) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_FORK)
        : "memory"
    );
    return ret;
}

static inline int sys_execve(const char *path, char *const argv[], char *const envp[]) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_EXECVE), "b"(path), "c"(argv), "d"(envp)
        : "memory"
    );
    return ret;
}

static inline int sys_mkdir(const char *path) {
    int ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(SYS_MKDIR), "b"(path)
        : "memory"
    );
    return ret;
}

#endif

#ifndef FD_H
#define FD_H

#include <stdint.h>
#include <stdbool.h>
#include <sys/stat.h>
#include "vfs.h"

struct syscall_regs;

/* pipe_t is defined in pipe.h; include it here so the fd table
   knows the full type for the pointer field. */
#include "pipe.h"

#define FD_MAX      256
#define FD_STDIN    0
#define FD_STDOUT   1
#define FD_STDERR   2

/* Per-process open file descriptor */
typedef struct file {
    vfs_node_t node;
    uint32_t    offset;     /* current read/write offset */
    uint32_t    flags;      /* O_RDONLY, O_WRONLY, O_RDWR */
    uint32_t    refcount;   /* shared across dup/fork */
    bool        used;
    bool        is_pipe;
    struct pipe *pipe;          /* non-NULL only when is_pipe */
    struct local_socket *socket;
    struct net_socket *inet;
    uint32_t recv_timeout, send_timeout; /* socket timeouts in PIT ticks */
    struct shared_file *shared;
    uint8_t *snapshot;          /* optional generated-file contents, shared by dup/fork */
} file_t;

/* Open flags */
#define O_RDONLY    0x0000
#define O_WRONLY    0x0001
#define O_RDWR      0x0002
#define O_CREAT     0x0040
#define O_EXCL      0x0080
#define O_TRUNC     0x0200
#define O_APPEND    0x0400

/* Per-task fd table management */
file_t **fd_table_alloc(void);
void     fd_table_free(file_t **table);
int      fd_alloc(file_t **table, file_t *f);
file_t  *fd_get_file(file_t **table, int fd);
int      fd_close(file_t **table, int fd);
void     file_put(file_t *file);

/* File open / pipe creation (uses current_task's table) */
int     do_open(const char *path, uint32_t flags);
int     fd_write_data(file_t *file, const void *data, uint32_t size);
int     do_close(int fd);
int     do_pipe(int pipefd[2]);
int     do_dup2(int oldfd, int newfd);
int     do_stat(const char *pathname, struct stat *statbuf);
int     do_lseek(int fd, uint32_t offset, int whence);
int     do_getdents(int fd, struct dirent *dirp, uint32_t count);
int     do_getcwd(char *buf, uint32_t size);
int     do_chdir(const char *path);
int     do_access(const char *pathname, int mode);
int     do_mkdir(const char *path);
int     do_remove(const char *path, bool directory);
int     do_rename(const char *old, const char *path);
int     do_touch(const char *path, bool create);
int     do_kill(int pid, int sig);
void   *do_signal(int signum, void *handler);
int     do_getpid(void);
int     do_getppid(void);
int      do_brk(void *brk);
int     do_fb_get(uint32_t *fb_addr, uint32_t *fb_w, uint32_t *fb_h);
int     do_fork(struct syscall_regs *regs);
int     do_waitpid(int pid, int *status, int options, struct syscall_regs *regs);
int     do_execve(const char *path, char *const argv[], char *const envp[], struct syscall_regs *regs);
int     do_socket(int domain, int type, int protocol);
int     socket_call(unsigned op, const uint32_t *args);
int     socket_call_user(unsigned op, uint32_t args);
int     inet_io(file_t *file, void *buf, unsigned len, bool write);
int     do_bind(int sockfd, const void *addr, uint32_t addrlen);
int     do_listen(int sockfd, int backlog);
int     do_accept(int sockfd, void *addr, uint32_t *addrlen);
int     do_connect(int sockfd, const void *addr, uint32_t addrlen);
void    local_socket_close(struct local_socket *socket);
int     local_socket_io(struct local_socket *socket, void *buf, uint32_t len, bool write);
int     do_send_fd(int socket, int fd);
int     do_recv_fd(int socket);
int     do_memfd_create(uint32_t size);
void    shared_file_close(struct shared_file *file);
void   *do_mmap(void *addr, uint32_t length, int prot, int flags, int fd, uint32_t offset);
int     do_munmap(void *addr, uint32_t length);
int     do_clock_gettime(int clk_id, void *tp);
int     do_nanosleep(const void *req, void *rem);

/* Create the standard fd table with stdin / stdout / stderr wired to tty */
file_t **fd_table_create_default(void);

/* Duplicate an fd table for fork (refcounts++). */
file_t **fd_table_dup(file_t **src);

/* Kernel continuations that finish a blocking pipe read/write after the
   task is woken. Return values are consumed by boot.s (see task.h). */
uint32_t pipe_read_cont(void);
uint32_t pipe_write_cont(void);

#endif /* FD_H */

#ifndef AG_FILES_H
#define AG_FILES_H
#include "kernel.h"
#include <fcntl.h>
#define O_NONBLOCK 04000
#define O_DIRECTORY 0200000
#define O_CLOEXEC 02000000
#define PIPE_CAP 4096
struct pipe_buf {
    unsigned head, size, readers, writers;
    uint8_t data[PIPE_CAP];
};
enum kind { TTY, DISK, PIPE, REPORT, ZERO, SINK, PROC_DIR, EPOLL, INET, AUDIO, UART2, LOCAL, SHARED };
struct file {
    enum kind kind;
    unsigned refs, flags, off;
    vfs_node_t node;
    struct pipe_buf *pipe;
    struct local *local;
    void **pages;
    struct net_socket *socket;
    unsigned send_timeout, recv_timeout;
    bool connecting;
    char *report;
    char path[PATH_LEN];
    struct watch *watches, *observed;
};

struct file *new_file(enum kind, unsigned);
void drop(struct file *);
int vacant(struct process *, unsigned);
int open_file(struct process *, char *, unsigned, unsigned);
int transfer(struct task *, struct file *, uintptr_t, unsigned, bool);
int special(const char *);
void fill(vfs_node_t *, unsigned);
bool path_at(struct process *, int, uintptr_t, char *);
void file_changed(struct file *);
void forget_watches(struct file *);
long events(struct task *);
bool audio_present(void);
int audio_write(struct task *,struct file *,void *,unsigned);
bool uart_open(void);
void uart_close(void);
int uart_io(struct task *,struct file *,uint8_t *,unsigned,bool);
int local_io(struct local *,void *,unsigned,bool);
void local_close(struct local *);
long local_call(struct task *);
long display_call(struct task *);
long socket_call(struct task *);
int socket_io(struct task *, struct file *, void *, unsigned, bool, unsigned);
#endif

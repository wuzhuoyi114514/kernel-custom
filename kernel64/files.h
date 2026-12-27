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
enum kind { TTY, DISK, PIPE, REPORT, ZERO, SINK, PROC_DIR, EPOLL, INET, AUDIO, UART2, LOCAL, SHARED, EVENTFD, TIMERFD, SIGNALFD, USER_PCI, PTY_MASTER, PTY_SLAVE };
struct pty_pair;
struct file {
    enum kind kind;
    unsigned refs, flags, off;
    vfs_node_t node;
    struct pipe_buf *pipe;
    struct local *local;
    struct pci_export *device;
    void **pages;
    unsigned seals;
    struct net_socket *socket;
    struct pty_pair *pty;
    unsigned send_timeout, recv_timeout;
    bool connecting;
    bool semaphore;
    union {
        uint64_t counter, mask;
        struct {
            uint64_t expires, period;
            bool realtime;
        };
    };
    char *report;
    char path[PATH_LEN];
    struct watch *watches, *observed;
    struct file *flock_next;
    unsigned flock_mode;
};

struct file *new_file(enum kind, unsigned);
void drop(struct file *);
void user_pci_close(struct file *);
long user_pci_ioctl(struct process *, struct file *, unsigned, uintptr_t);
long user_pci_window(struct file *, uint64_t, size_t, bool);
void unlock_file(struct process *, struct file *);
void flock_release(struct file *);
long flock_op(struct task *, struct file *, unsigned);
bool file_mapped(unsigned ino);
void *map_disk_page(vfs_node_t *, unsigned off, bool writable);
int disk_transfer(vfs_node_t *, unsigned, unsigned, uint8_t *, bool);
long record_lock(struct task *, struct file *, unsigned, uintptr_t);
int vacant(struct process *, unsigned);
int open_file(struct process *, char *, unsigned, unsigned);
int transfer(struct task *, struct file *, uintptr_t, unsigned, bool);
int special(const char *);
void fill(vfs_node_t *, unsigned);
int lookup_ids(struct process *, const char *, vfs_node_t *, bool);
bool permitted_ids(struct process *, const vfs_node_t *, unsigned, bool);
bool path_at(struct process *, int, uintptr_t, char *);
int remove_path(struct process *, char *, bool);
void file_changed(struct file *);
void forget_watches(struct file *);
long events(struct task *);
bool source_ready(struct task *, struct file *);
long source_op(struct task *, struct file *);
int source_read(struct task *, struct file *, uintptr_t, unsigned);
bool audio_present(void);
int audio_write(struct task *,struct file *,void *,unsigned);
bool uart_open(void);
void uart_close(void);
int uart_io(struct task *,struct file *,uint8_t *,unsigned,bool);
int local_io(struct task *,struct file *,void *,unsigned,bool);
unsigned local_ready(struct local *);
long linux_local(struct task *);
int shared_resize(struct file *,size_t);
int shared_io(struct file *,void *,unsigned,bool);
void local_close(struct local *);
long local_call(struct task *);
long display_call(struct task *);
long display_ioctl(struct task *, struct file *, unsigned, uintptr_t);
void display_close(struct file *);
int pty_open(struct process *, struct file *, const char *);
void pty_close(struct file *);
int pty_io(struct task *, struct file *, void *, unsigned, bool);
int pty_ready(struct file *);
long pty_ioctl(struct task *, struct file *, unsigned, uintptr_t);
long socket_call(struct task *);
int socket_retry(struct task *, struct file *, int, unsigned, unsigned);
int socket_timeout(struct task *, struct file *, unsigned, unsigned, uintptr_t, size_t);
int socket_io(struct task *, struct file *, void *, unsigned, bool, unsigned);
#endif

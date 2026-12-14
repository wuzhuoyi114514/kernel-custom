/* Nonblocking local streams. Syscall entry serializes operations on this CPU.
 * A listener owns pending endpoints until accept transfers them to an fd. */
#include "task.h"
#include "memory.h"
#include "string.h"
#include <sys/socket.h>
#include <errno.h>

#define BACKLOG 8
#define RIGHTS 8
struct local_socket {
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    struct local_socket *next, *peer;
    struct local_socket *pending[BACKLOG];
    unsigned count, limit;
    pipe_t *in;
    file_t *rights[RIGHTS];
    unsigned nrights;
};
static struct local_socket *bound;

static struct local_socket *lookup(int fd) {
    file_t *f = current_task ? fd_get_file(current_task->fd_table, fd) : NULL;
    return f ? f->socket : NULL;
}

static int install(struct local_socket *s) {
    file_t *f = kcalloc(1, sizeof(*f));
    if (!f) return -ENOMEM;
    f->socket = s;
    f->flags = O_RDWR;
    f->used = true;
    int fd = fd_alloc(current_task->fd_table, f);
    if (fd < 0) kfree(f);
    return fd;
}

int do_socket(int domain, int type, int protocol) {
    if (!current_task || domain != AF_UNIX || type != SOCK_STREAM || protocol) return -EINVAL;
    struct local_socket *s = kcalloc(1, sizeof(*s));
    if (!s) return -ENOMEM;
    int fd = install(s);
    if (fd < 0) kfree(s);
    return fd;
}

static const char *path_of(const struct sockaddr_un *addr, uint32_t len) {
    if (!current_task || len < 4 || len > sizeof(*addr) ||
        !paging_user_buffer(current_task->page_directory, (uint32_t)addr, len, false) ||
        addr->sun_family != AF_UNIX || !addr->sun_path[0]) return NULL;
    for (unsigned i = 1; i < len - sizeof(addr->sun_family); i++)
        if (!addr->sun_path[i]) return addr->sun_path;
    return NULL;
}

static struct local_socket *find_bound(const char *path) {
    for (struct local_socket *s = bound; s; s = s->next)
        if (!strcmp(s->path, path)) return s;
    return NULL;
}

int do_bind(int fd, const void *addr, uint32_t len) {
    struct local_socket *s = lookup(fd);
    const char *path = path_of(addr, len);
    if (!s || !path || s->in || s->path[0]) return -EINVAL;
    if (find_bound(path)) return -EEXIST;
    strcpy(s->path, path);
    s->next = bound;
    bound = s;
    return 0;
}

int do_listen(int fd, int backlog) {
    struct local_socket *s = lookup(fd);
    if (!s || !s->path[0] || backlog < 1) return -EINVAL;
    s->limit = backlog > BACKLOG ? BACKLOG : backlog;
    return 0;
}

int do_connect(int fd, const void *addr, uint32_t len) {
    struct local_socket *s = lookup(fd);
    const char *path = path_of(addr, len);
    if (!s || !path || s->in || s->path[0]) return -EINVAL;
    struct local_socket *listener = find_bound(path);
    if (!listener || !listener->limit) return -ENOENT;
    if (listener->count >= listener->limit) return -EAGAIN;
    struct local_socket *peer = kcalloc(1, sizeof(*peer));
    if (!peer) return -ENOMEM;
    peer->in = pipe_alloc();
    if (!peer->in || !(s->in = pipe_alloc())) {
        pipe_unref(peer->in);
        kfree(peer);
        return -ENOMEM;
    }
    s->peer = peer;
    peer->peer = s;
    listener->pending[listener->count++] = peer;
    return 0;
}

int do_accept(int fd, void *addr, uint32_t *len) {
    struct local_socket *s = lookup(fd);
    if (!s || !s->limit) return -EINVAL;
    if (!s->count) return -EAGAIN;
    if (addr) {
        uint32_t *pd = current_task->page_directory;
        if (!paging_user_buffer(pd, (uint32_t)len, sizeof(*len), true) || *len < 2 ||
            !paging_user_buffer(pd, (uint32_t)addr, 2, true)) return -EFAULT;
        ((struct sockaddr *)addr)->sa_family = AF_UNIX;
        *len = 2; /* anonymous peer */
    }
    int result = install(s->pending[0]);
    if (result >= 0) memmove(s->pending, s->pending + 1, --s->count * sizeof(s->pending[0]));
    return result;
}

int local_socket_io(struct local_socket *s, void *buf, uint32_t len, bool write) {
    if (!s->in) return -EINVAL;
    if (!len) return 0;
    if (!paging_user_buffer(current_task->page_directory, (uint32_t)buf, len, !write)) return -EFAULT;
    if (write && !s->peer) return -EPIPE;
    int n = write ? pipe_write(s->peer->in, buf, len) : pipe_read(s->in, buf, len);
    return n < 0 ? -EAGAIN : n;
}

/* Ordered out-of-band queue. Only shared files are transferable, so queued
 * references cannot form cycles. Send the fd before its associated bytes. */
int do_send_fd(int fd, int passed) {
    struct local_socket *s = lookup(fd);
    if (!s || !s->peer) return -EPIPE;
    file_t *f = fd_get_file(current_task->fd_table, passed);
    if (!f || !f->shared) return -EBADF;
    if (s->peer->nrights == RIGHTS) return -EAGAIN;
    f->refcount++;
    s->peer->rights[s->peer->nrights++] = f;
    return 0;
}

int do_recv_fd(int fd) {
    struct local_socket *s = lookup(fd);
    if (!s || !s->in) return -EINVAL;
    if (!s->nrights) return s->peer ? -EAGAIN : -EPIPE;
    int result = fd_alloc(current_task->fd_table, s->rights[0]);
    if (result < 0) return -EMFILE;
    file_put(s->rights[0]);
    memmove(s->rights, s->rights + 1, --s->nrights * sizeof(s->rights[0]));
    return result;
}

void local_socket_close(struct local_socket *s) {
    if (s->path[0]) {
        struct local_socket **link = &bound;
        while (*link != s) link = &(*link)->next;
        *link = s->next;
    }
    if (s->peer) {
        s->peer->peer = NULL;
        s->peer->in->write_closed = true;
    }
    while (s->count) local_socket_close(s->pending[--s->count]);
    while (s->nrights) file_put(s->rights[--s->nrights]);
    pipe_unref(s->in);
    kfree(s);
}

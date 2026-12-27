/* Local streams share their byte and descriptor queues across both ABIs.
 * Queued rights own references until receive or disconnect. Linux rights are
 * associated with their position in the stream, including across short I/O. */
#include "files.h"
#include "linux64.h"
#include <sys/socket.h>
#include <sys/mman.h>
#define BACKLOG 8
#define RIGHTS 32
#define SHARED_LIMIT (16 * 1024 * 1024UL)
#define CMSG_CLOEXEC 0x40000000u
#define CTRUNC 8u
struct right { struct file *file; uint64_t at; };
struct local {
    struct local *peer, *next;
    struct file *file;
    unsigned uid, gid, pid, backlog, pending, size, count;
    uint64_t head, tail;
    char path[108];
    bool connected;
    struct file *children[BACKLOG];
    struct right rights[RIGHTS];
    uint8_t data[8192];
};
static struct local *bound;
static struct file *endpoint(struct process *p, unsigned flags) {
    struct file *f = new_file(LOCAL, O_RDWR | flags);
    if (!f) return NULL;
    f->local = kcalloc(1, sizeof(struct local));
    if (!f->local) { drop(f); return NULL; }
    f->local->file = f;
    f->local->uid = p->uid;
    f->local->gid = p->gid;
    f->local->pid = p->pid;
    f->node.uid = p->uid; f->node.gid = p->gid;
    return f;
}
unsigned local_ready(struct local *s) {
    if (s->backlog) return s->pending ? 1 : 0;
    if (!s->connected) return 16;
    return (s->size ? 1u : 0) | (!s->peer ? 1u | 8u | 16u :
           s->peer->size < sizeof(s->peer->data) ? 4u : 0);
}
void local_close(struct local *s) {
    if (!s) return;
    if (s->peer) {
        s->peer->peer = NULL;
        file_changed(s->peer->file);
    }
    struct local **at = &bound;
    while (*at && *at != s) at = &(*at)->next;
    if (*at) *at = s->next;
    for (unsigned i = 0; i < s->pending; i++) drop(s->children[i]);
    for (unsigned i = 0; i < s->count; i++) drop(s->rights[i].file);
    kfree(s);
}
static void consume_bytes(struct local *s, unsigned n) {
    s->size -= n;
    s->head += n;
    memmove(s->data, s->data + n, s->size);
    file_changed(s->file);
    if (s->peer) file_changed(s->peer->file);
}
static int waiting(struct task *t, struct file *f, int rc, unsigned flags, bool write) {
    if (rc == -EAGAIN && (t->pending & ~t->blocked) &&
        !(f->flags & O_NONBLOCK) && !(flags & MSG_DONTWAIT))
        rc = -EINTR;
    return socket_retry(t, f, rc, write ? f->send_timeout : f->recv_timeout, flags);
}
int local_io(struct task *t, struct file *f, void *data, unsigned n, bool write) {
    struct local *s = f->local;
    if (!s->connected) return waiting(t, f, -ENOTCONN, 0, write);
    if (write) {
        struct local *r = s->peer;
        if (!r) {
            if (t->proc->linux_abi) send_signal(t, 13, t->proc->pid);
            return waiting(t, f, -EPIPE, 0, true);
        }
        n = MIN(n, sizeof(r->data) - r->size);
        if (!n) return waiting(t, f, -EAGAIN, 0, true);
        memcpy(r->data + r->size, data, n);
        r->size += n; r->tail += n;
        file_changed(r->file); file_changed(f);
    } else {
        if (!s->size) return waiting(t, f, s->peer ? -EAGAIN : 0, 0, false);
        n = MIN(n, s->size);
        memcpy(data, s->data, n);
        if (t->proc->linux_abi) {
            unsigned count = 0;
            while (count < s->count && s->rights[count].at < s->head + n)
                drop(s->rights[count++].file);
            s->count -= count;
            memmove(s->rights, s->rights + count, s->count * sizeof(*s->rights));
        }
        consume_bytes(s, n);
    }
    t->event_retry = false;
    return n;
}
static int install(struct process *p, struct file *f, bool clo) {
    if (!f) return -ENOMEM;
    int fd = vacant(p, 0);
    if (fd < 0) { drop(f); return fd; }
    p->files[fd] = f; p->cloexec[fd] = clo;
    return fd;
}
int shared_resize(struct file *f, size_t size) {
    if (size > SHARED_LIMIT) return -EFBIG;
    size_t old = f->node.size, before = UP(old) / PAGE, after = UP(size) / PAGE;
    if ((size < old && (f->seals & 2)) || (size > old && (f->seals & 4))) return -EPERM;
    if (after > before) {
        void **pages = kcalloc(after, sizeof(void *));
        if (!pages) return -ENOMEM;
        if (before) memcpy(pages, f->pages, before * sizeof(void *));
        for (size_t i = before; i < after; i++) {
            pages[i] = alloc_user_page();
            if (!pages[i]) {
                while (i > before) page_put(pages[--i]);
                kfree(pages); return -ENOMEM;
            }
        }
        kfree(f->pages); f->pages = pages;
    } else {
        for (size_t i = after; i < before; i++) page_put(f->pages[i]);
    }
    if (size < old && size % PAGE)
        memset((uint8_t *)f->pages[size / PAGE] + size % PAGE, 0, PAGE - size % PAGE);
    f->node.size = size;
    return 0;
}
static int shared(struct process *p, size_t size, bool clo, bool sealing) {
    struct file *f = new_file(SHARED, O_RDWR);
    if (!f) return -ENOMEM;
    f->node.mode = 0100600; f->node.uid = p->uid; f->node.gid = p->gid;
    f->seals = sealing ? 0 : 1;
    int rc = shared_resize(f, size);
    if (rc) { drop(f); return rc; }
    return install(p, f, clo);
}
int shared_io(struct file *f, void *data, unsigned n, bool write) {
    if (write) {
        if (f->seals & 8) return -EPERM;
        if (f->off > SHARED_LIMIT || n > SHARED_LIMIT - f->off) return -EFBIG;
        if (f->off + n > f->node.size) {
            int rc = shared_resize(f, f->off + n);
            if (rc) return rc;
        }
    } else {
        if (f->off >= f->node.size) return 0;
        n = MIN(n, f->node.size - f->off);
    }
    for (unsigned done = 0; done < n;) {
        unsigned len = MIN(n - done, PAGE - f->off % PAGE);
        void *page = (uint8_t *)f->pages[f->off / PAGE] + f->off % PAGE;
        if (write) memcpy(page, (uint8_t *)data + done, len);
        else memcpy((uint8_t *)data + done, page, len);
        done += len; f->off += len;
    }
    return n;
}
static int take(struct process *p, struct file **q, unsigned *n, bool clo) {
    if (!*n) return -EAGAIN;
    if (vacant(p, 0) < 0) return -EMFILE;
    struct file *f = *q;
    memmove(q, q + 1, --*n * sizeof(*q));
    return install(p, f, clo);
}
static int address(struct task *t, struct local *s, uintptr_t ptr, size_t size, bool bind_socket) {
    struct process *p = t->proc;
    if (s->connected || s->path[0]) return -EINVAL;
    struct sockaddr_un addr = {0};
    if (size < 3 || size > sizeof(addr)) return -EINVAL;
    if (!user_range(p->mm, ptr, size, false)) return -EFAULT;
    memcpy(&addr, (void *)ptr, size);
    if (addr.sun_family != AF_UNIX || !addr.sun_path[0] || addr.sun_path[107]) return -EINVAL;
    if (bind_socket) {
        /* The socket itself currently lives in memory, but creating a
         * pathname socket still requires write and search on its parent. */
        char dir[PATH_LEN];
        unsigned n = 0;
        if (addr.sun_path[0] != '/') {
            n = strlen(p->cwd);
            if (n + 1 + strlen(addr.sun_path) >= sizeof(dir)) return -ENAMETOOLONG;
            memcpy(dir, p->cwd, n);
            if (n > 1) dir[n++] = '/';
        }
        strcpy(dir + n, addr.sun_path);
        n = strlen(dir);
        if (dir[n - 1] == '/') return -EISDIR;
        while (n && dir[n - 1] != '/') n--;
        dir[n > 1 ? n - 1 : n] = 0;
        vfs_node_t parent;
        int err = lookup(p, dir, &parent);
        if (err) return err;
        if (parent.type != VFS_TYPE_DIR) return -ENOTDIR;
        if (!permitted(p, &parent, 3)) return -EACCES;
    }
    struct local *server = bound;
    while (server && (server->uid != p->uid || strcmp(server->path, addr.sun_path))) server = server->next;
    if (bind_socket) {
        if (server) return -EADDRINUSE;
        strcpy(s->path, addr.sun_path); s->next = bound; bound = s;
        return 0;
    }
    if (!server || !server->backlog) return -ECONNREFUSED;
    if (server->pending >= server->backlog) return -EAGAIN;
    struct file *child = endpoint(p, s->file->flags & O_NONBLOCK);
    if (!child) return -ENOMEM;
    /* The accepted endpoint has the listening process's credentials. */
    child->local->uid = server->uid; child->local->gid = server->gid; child->local->pid = server->pid;
    server->children[server->pending++] = child;
    child->local->peer = s; s->peer = child->local;
    s->connected = s->peer->connected = true;
    file_changed(server->file); file_changed(s->file);
    return 0;
}
long local_call(struct task *t) {
    struct process *p = t->proc;
    unsigned nr = t->regs.rax, fd = t->regs.rbx;
    uintptr_t arg = t->regs.rcx;
    if (nr == SYS_MEMFD_CREATE) {
        if (!fd || fd > 1024 * 1024) return -EINVAL;
        return shared(p, fd, false, true);
    }
    if (nr == SYS_SOCKET) {
        if (arg != SOCK_STREAM || t->regs.rdx) return -EPROTONOSUPPORT;
        return install(p, endpoint(p, O_NONBLOCK), false);
    }
    if (fd >= MAX_FD || !p->files[fd]) return -EBADF;
    struct local *s = p->files[fd]->local;
    if (!s) return -ENOTSOCK;
    if (nr == SYS_SEND_FD) {
        if (!s->peer) return -ENOTCONN;
        if (arg >= MAX_FD || !p->files[arg] || p->files[arg]->kind != SHARED) return -EBADF;
        struct local *r = s->peer;
        if (r->count == RIGHTS) return -EAGAIN;
        r->rights[r->count++] = (struct right){p->files[arg], r->tail};
        p->files[arg]->refs++;
        return 0;
    }
    if (nr == SYS_RECV_FD) {
        if (!s->count) return -EAGAIN;
        if (vacant(p, 0) < 0) return -EMFILE;
        struct file *f = s->rights[0].file;
        memmove(s->rights, s->rights + 1, --s->count * sizeof(*s->rights));
        return install(p, f, false);
    }
    if (nr == SYS_LISTEN) {
        if (!s->path[0] || !arg) return -EINVAL;
        s->backlog = MIN(arg, BACKLOG); return 0;
    }
    if (nr == SYS_ACCEPT) {
        if (!s->backlog) return -EINVAL;
        int child = take(p, s->children, &s->pending, false);
        if (child >= 0) p->files[child]->flags = O_RDWR | O_NONBLOCK;
        return child;
    }
    return address(t, s, arg, t->regs.rdx, nr == SYS_BIND);
}

/* Linux x86-64 layouts use 64-bit iov/cmsg lengths and 8-byte alignment. */
struct lx_iov { uintptr_t base; size_t len; };
struct lx_msg {
    uintptr_t name; uint32_t namelen, pad;
    uintptr_t iov; size_t iovlen;
    uintptr_t control; size_t controllen;
    unsigned flags, pad2;
};
struct lx_cmsg { size_t len; int level, type; };
_Static_assert(sizeof(struct lx_msg) == 56 && sizeof(struct lx_cmsg) == 16, "Linux messages");
static long message_io(struct task *t, struct file *f, uintptr_t ptr, unsigned flags, bool write) {
    struct process *p = t->proc; struct local *s = f->local;
    if (flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL | CMSG_CLOEXEC)) return -EOPNOTSUPP;
    if (!user_range(p->mm, ptr, sizeof(struct lx_msg), !write)) return -EFAULT;
    struct lx_msg m; memcpy(&m, (void *)ptr, sizeof m);
    if (m.iovlen > 1024 || m.controllen > 4096) return -EMSGSIZE;
    if (write && m.name) return -EISCONN;
    if (!user_range(p->mm, m.iov, m.iovlen * sizeof(struct lx_iov), false) ||
        (m.controllen && !user_range(p->mm, m.control, m.controllen, !write))) return -EFAULT;
    size_t total = 0;
    for (size_t i = 0; i < m.iovlen; i++) {
        struct lx_iov v; memcpy(&v, (void *)(m.iov + i * sizeof v), sizeof v);
        if (v.len > 65536 - total) return -EMSGSIZE;
        if (v.len && !user_range(p->mm, v.base, v.len, !write)) return -EFAULT;
        total += v.len;
    }
    if (!total) return 0;
    if (!s->connected) return -ENOTCONN;
    struct file *rights[RIGHTS]; unsigned count = 0;
    if (write) {
        for (size_t off = 0; off + sizeof(struct lx_cmsg) <= m.controllen;) {
            struct lx_cmsg h; memcpy(&h, (void *)(m.control + off), sizeof h);
            if (h.len < sizeof h || h.len > m.controllen - off) return -EINVAL;
            if (h.level != SOL_SOCKET || h.type != 1) return -EOPNOTSUPP;
            size_t bytes = h.len - sizeof h;
            if (bytes % sizeof(int) || bytes / sizeof(int) > RIGHTS - count) return -EINVAL;
            for (size_t i = 0; i < bytes / sizeof(int); i++) {
                int fd; memcpy(&fd, (void *)(m.control + off + sizeof h + i * 4), 4);
                if ((unsigned)fd >= MAX_FD || !p->files[fd]) return -EBADF;
                /* Socket reference cycles require Unix socket garbage collection. */
                if (p->files[fd]->kind == LOCAL || p->files[fd]->kind == USER_PCI)
                    return -EOPNOTSUPP;
                rights[count++] = p->files[fd];
            }
            off += (h.len + 7) & ~7UL;
        }
        struct local *dst = s->peer;
        if (!dst) {
            if (!(flags & MSG_NOSIGNAL)) send_signal(t, 13, p->pid);
            return -EPIPE;
        }
        if (count > RIGHTS - dst->count || dst->size == sizeof(dst->data))
            return waiting(t, f, -EAGAIN, flags, true);
        total = MIN(total, sizeof(dst->data) - dst->size);
        for (unsigned i = 0; i < count; i++) {
            rights[i]->refs++;
            dst->rights[dst->count++] = (struct right){rights[i], dst->tail};
        }
        size_t done = 0;
        for (size_t i = 0; i < m.iovlen && done < total; i++) {
            struct lx_iov v; memcpy(&v, (void *)(m.iov + i * sizeof v), sizeof v);
            size_t n = MIN(v.len, total - done);
            memcpy(dst->data + dst->size + done, (void *)v.base, n); done += n;
        }
        dst->size += total; dst->tail += total;
        file_changed(dst->file); file_changed(f);
        return total;
    }
    if (!s->size) return waiting(t, f, s->peer ? -EAGAIN : 0, flags, false);
    total = MIN(total, s->size);
    size_t done = 0;
    for (size_t i = 0; i < m.iovlen && done < total; i++) {
        struct lx_iov v; memcpy(&v, (void *)(m.iov + i * sizeof v), sizeof v);
        size_t n = MIN(v.len, total - done);
        memcpy((void *)v.base, s->data + done, n); done += n;
    }
    unsigned received = 0; m.flags = 0;
    size_t capacity = m.controllen >= 20 ? (m.controllen - 16) / 4 : 0;
    while (count < s->count && s->rights[count].at < s->head + total) {
        struct file *right = s->rights[count++].file;
        int fd = received < capacity ? vacant(p, 0) : -EMFILE;
        if (fd < 0) { drop(right); m.flags |= CTRUNC; continue; }
        p->files[fd] = right; p->cloexec[fd] = !!(flags & CMSG_CLOEXEC);
        memcpy((void *)(m.control + 16 + received * 4), &fd, 4); received++;
    }
    s->count -= count;
    memmove(s->rights, s->rights + count, s->count * sizeof(*s->rights));
    if (received) {
        struct lx_cmsg h = {16 + received * 4, SOL_SOCKET, 1};
        memcpy((void *)m.control, &h, sizeof h);
        size_t len = MIN(m.controllen, (h.len + 7) & ~7UL);
        if (len > h.len) memset((void *)(m.control + h.len), 0, len - h.len);
        m.controllen = len;
    } else m.controllen = 0;
    m.namelen = 0;
    memcpy((void *)ptr, &m, sizeof m);
    consume_bytes(s, total);
    return total;
}
long linux_local(struct task *t) {
    struct frame *r = &t->regs; struct process *p = t->proc;
    uintptr_t a = r->rdi, b = r->rsi, c = r->rdx, d = r->r10;
    unsigned nr = r->rax;
    if (nr == LX_memfd_create) {
        char name[250];
        if (!user_string(p->mm, a, name, sizeof name)) return -EFAULT;
        if (b & ~3u) return -EINVAL;
        return shared(p, 0, b & 1, b & 2);
    }
    if (nr == LX_socket || nr == LX_socketpair) {
        if (a != AF_UNIX) return -EAFNOSUPPORT;
        if ((b & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) != SOCK_STREAM || c) return -EPROTONOSUPPORT;
        if (nr == LX_socketpair && !user_range(p->mm, d, 8, true)) return -EFAULT;
        int one = install(p, endpoint(p, b & SOCK_NONBLOCK ? O_NONBLOCK : 0), b & SOCK_CLOEXEC);
        if (one < 0 || nr == LX_socket) return one;
        int two = install(p, endpoint(p, b & SOCK_NONBLOCK ? O_NONBLOCK : 0), b & SOCK_CLOEXEC);
        if (two < 0) { drop(p->files[one]); p->files[one] = NULL; return two; }
        struct local *s = p->files[one]->local, *peer = p->files[two]->local;
        s->peer = peer; peer->peer = s; s->connected = peer->connected = true;
        int pair[2] = {one, two}; memcpy((void *)d, pair, sizeof pair); return 0;
    }
    struct file *f = a < MAX_FD ? p->files[a] : NULL;
    if (!f) return -EBADF;
    struct local *s = f->local;
    if (!s) return -ENOTSOCK;
    switch (nr) {
    case LX_bind: case LX_connect: return address(t, s, b, c, nr == LX_bind);
    case LX_listen:
        if (!s->path[0] || s->connected) return -EINVAL;
        s->backlog = (int)b < 1 ? 1 : MIN(b, BACKLOG); return 0;
    case LX_accept: case LX_accept4: {
        if (!s->backlog) return -EINVAL;
        unsigned flags = nr == LX_accept4 ? d : 0;
        if (flags & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) return -EINVAL;
        if (b && (!user_range(p->mm, c, 4, true))) return -EFAULT;
        if (b) {
            unsigned len = MIN(*(unsigned *)c, 2u);
            if (!user_range(p->mm, b, len, true)) return -EFAULT;
            uint16_t family = AF_UNIX; memcpy((void *)b, &family, len); *(unsigned *)c = 2;
        }
        int fd = take(p, s->children, &s->pending, flags & SOCK_CLOEXEC);
        if (fd < 0) return waiting(t, f, fd, 0, false);
        t->event_retry = false;
        p->files[fd]->flags = O_RDWR | (flags & SOCK_NONBLOCK ? O_NONBLOCK : 0);
        file_changed(f); return fd;
    }
    case LX_setsockopt: return socket_timeout(t, f, b, c, d, r->r8);
    case LX_sendmsg: case LX_recvmsg: {
        long result = message_io(t, f, b, c, nr == LX_sendmsg);
        if (t->state != WAIT_EVENT) t->event_retry = false;
        return result;
    }
    case LX_getsockopt: {
        if (b != SOL_SOCKET) return -ENOPROTOOPT;
        int values[3] = {0}; unsigned size = 4;
        if (c == 3) values[0] = SOCK_STREAM;
        else if (c == 17) {
            if (!s->peer) return -ENOTCONN;
            values[0] = s->peer->pid; values[1] = s->peer->uid; values[2] = s->peer->gid; size = 12;
        } else if (c != SO_ERROR) return -ENOPROTOOPT;
        if (!user_range(p->mm, r->r8, 4, true)) return -EFAULT;
        unsigned len = MIN(*(unsigned *)r->r8, size);
        if (!user_range(p->mm, d, len, true)) return -EFAULT;
        memcpy((void *)d, values, len); *(unsigned *)r->r8 = len; return 0;
    }
    case LX_getsockname: case LX_getpeername: {
        if (nr == LX_getpeername && !s->peer) return -ENOTCONN;
        struct local *named = nr == LX_getpeername ? s->peer : s;
        struct sockaddr_un addr = {.sun_family = AF_UNIX};
        strcpy(addr.sun_path, named->path);
        unsigned size = 2 + (addr.sun_path[0] ? strlen(addr.sun_path) + 1 : 0);
        if (!user_range(p->mm, c, 4, true)) return -EFAULT;
        unsigned len = MIN(*(unsigned *)c, size);
        if (!user_range(p->mm, b, len, true)) return -EFAULT;
        memcpy((void *)b, &addr, len); *(unsigned *)c = size; return 0;
    }
    default: return -EOPNOTSUPP;
    }
}

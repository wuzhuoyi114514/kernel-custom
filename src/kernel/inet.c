/* Native socket calls and the two i386 Linux entry conventions converge here.
 * The syscall gate masks IRQs. Drop that exclusion only while waiting, never
 * with packet storage borrowed or an operation half applied. */
#include "task.h"
#include "memory.h"
#include "net.h"
#include <netinet/in.h>
#include <errno.h>

static bool valid(uint32_t ptr, unsigned n, bool write) {
    return !n || paging_user_buffer(current_task->page_directory, ptr, n, write);
}

static int install(struct net_socket *s, unsigned flags) {
    file_t *file = kcalloc(1, sizeof(*file));
    if (!file) { net_close(s); return -ENOMEM; }
    file->used = true;
    file->inet = s;
    file->node.mode = 0140600;
    file->flags = O_RDWR | (flags & SOCK_NONBLOCK);
    int fd = fd_alloc(current_task->fd_table, file);
    if (fd < 0) {
        net_close(s);
        kfree(file);
        return -EMFILE;
    }
    current_task->close_on_exec[fd] = !!(flags & SOCK_CLOEXEC);
    return fd;
}

static int address_in(uint32_t ptr, unsigned len, struct endpoint *out) {
    struct sockaddr_in addr;
    if (len < sizeof(addr)) return -EINVAL;
    if (!valid(ptr, sizeof(addr), false)) return -EFAULT;
    memcpy(&addr, (void *)ptr, sizeof(addr));
    if (addr.sin_family != AF_INET) return -EAFNOSUPPORT;
    *out = (struct endpoint){ntohl(addr.sin_addr.s_addr), ntohs(addr.sin_port)};
    return 0;
}

/* Snapshot the user's capacity before a wait. A shared page could change
 * while another task runs. Check both ranges before dequeuing any data. */
struct output { uint32_t addr, length, capacity; };
static int prepare(struct output *out, uint32_t addr, uint32_t length, unsigned size) {
    if (!valid(length, 4, true)) return -EFAULT;
    unsigned n;
    memcpy(&n, (void *)length, 4);
    if (n > size) n = size;
    if (!valid(addr, n, true)) return -EFAULT;
    *out = (struct output){addr, length, n};
    return 0;
}
static void copy_out(struct output out, const void *data, unsigned size) {
    if (out.capacity) memcpy((void *)out.addr, data, out.capacity);
    memcpy((void *)out.length, &size, 4);
}
static void address_out(struct output out, struct endpoint ep) {
    if (!out.addr) return;
    struct sockaddr_in addr = {AF_INET, htons(ep.port), {htonl(ep.ip)}, {0}};
    copy_out(out, &addr, sizeof(addr));
}

static bool wait_tick(uint32_t start, uint32_t timeout) {
    if (timeout && net_ticks() - start >= timeout) return false;
    __asm__ volatile("sti; hlt; cli" ::: "memory");
    return true;
}

static int transfer(file_t *f, bool write, uint32_t buf, unsigned len, unsigned flags,
                    uint32_t addr, uint32_t addrlen) {
    struct endpoint ep = {0};
    struct output out = {0};
    if (flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL | (write ? 0 : MSG_PEEK | MSG_TRUNC)))
        return -EOPNOTSUPP;
    if (!valid(buf, len, !write)) return -EFAULT;
    if (addr) {
        int err = write ? address_in(addr, addrlen, &ep) :
                          prepare(&out, addr, addrlen, sizeof(struct sockaddr_in));
        if (err) return err;
    }
    uint32_t start = net_ticks(), timeout = write ? f->send_timeout : f->recv_timeout;
    int result;
    do {
        result = write ? net_send(f->inet, (void *)buf, len, addr ? &ep : NULL) :
                         net_recv(f->inet, (void *)buf, len, &ep, flags);
    } while (result == -EAGAIN && !(flags & MSG_DONTWAIT) && !(f->flags & SOCK_NONBLOCK) &&
             wait_tick(start, timeout));
    if (!write && result >= 0) address_out(out, ep);
    return result;
}

int inet_io(file_t *file, void *buf, unsigned len, bool write) {
    return transfer(file, write, (uint32_t)buf, len, 0, 0, 0);
}

static int option(file_t *file, bool set, const uint32_t *a) {
    struct output out;
    if (a[1] != SOL_SOCKET) return -ENOPROTOOPT;
    if (!set && a[2] == SO_ERROR) {
        if (prepare(&out, a[3], a[4], 4)) return -EFAULT;
        int err = net_error(file->inet);
        copy_out(out, &err, 4);
        return 0;
    }
    if (a[2] != SO_RCVTIMEO && a[2] != SO_SNDTIMEO) return -ENOPROTOOPT;
    uint32_t *ticks = a[2] == SO_RCVTIMEO ? &file->recv_timeout : &file->send_timeout;
    struct { uint32_t sec, usec; } tv;
    if (set) {
        if (a[4] < sizeof(tv)) return -EINVAL;
        if (!valid(a[3], sizeof(tv), false)) return -EFAULT;
        memcpy(&tv, (void *)a[3], sizeof(tv));
        if (tv.usec >= 1000000 || tv.sec > INT32_MAX / 100) return -EINVAL;
        *ticks = tv.sec * 100 + (tv.usec + 9999) / 10000;
    } else {
        if (prepare(&out, a[3], a[4], sizeof(tv))) return -EFAULT;
        tv.sec = *ticks / 100;
        tv.usec = *ticks % 100 * 10000;
        copy_out(out, &tv, sizeof(tv));
    }
    return 0;
}

int socket_call(unsigned op, const uint32_t *a) {
    if (!current_task) return -EBADF;
    const unsigned flags = SOCK_NONBLOCK | SOCK_CLOEXEC;
    bool native = !current_task->linux32.active;
    struct net_socket *s;
    int ret;
    if (op == SC_SOCKET) {
        if (native && a[0] == AF_UNIX) return do_socket(a[0], a[1], a[2]);
        if (a[0] != AF_INET) return -EAFNOSUPPORT;
        ret = net_open(a[1] & ~flags, a[2], &s);
        return ret ? ret : install(s, a[1]);
    }
    file_t *file = fd_get_file(current_task->fd_table, a[0]);
    if (!file) return -EBADF;
    if (native && file->socket) {
        switch (op) {
        case SC_BIND: return do_bind(a[0], (void *)a[1], a[2]);
        case SC_CONNECT: return do_connect(a[0], (void *)a[1], a[2]);
        case SC_LISTEN: return do_listen(a[0], a[1]);
        case SC_ACCEPT: return do_accept(a[0], (void *)a[1], (void *)a[2]);
        default: return -EOPNOTSUPP;
        }
    }
    s = file->inet;
    if (!s) return -ENOTSOCK;
    bool block = !(file->flags & SOCK_NONBLOCK);
    uint32_t start = net_ticks();
    struct endpoint ep;
    struct output out = {0};
    switch (op) {
    case SC_BIND: case SC_CONNECT:
        ret = address_in(a[1], a[2], &ep);
        if (ret) return ret;
        if (op == SC_BIND) return net_bind(s, ep);
        ret = net_connect(s, ep);
        while (ret == -EINPROGRESS && block && wait_tick(start, file->send_timeout))
            ret = net_connected(s);
        return ret;
    case SC_LISTEN: return net_listen(s, a[1]);
    case SC_ACCEPT: case SC_ACCEPT4: {
        unsigned options = op == SC_ACCEPT4 ? a[3] : 0;
        if (options & ~flags) return -EINVAL;
        if (a[1] && prepare(&out, a[1], a[2], sizeof(struct sockaddr_in))) return -EFAULT;
        struct net_socket *child;
        do { ret = net_accept(s, &child); }
        while (ret == -EAGAIN && block && wait_tick(start, file->recv_timeout));
        if (ret) return ret;
        net_name(child, true, &ep);
        ret = install(child, options);
        if (ret >= 0) address_out(out, ep);
        return ret;
    }
    case SC_GETSOCKNAME: case SC_GETPEERNAME:
        if (!a[1] || prepare(&out, a[1], a[2], sizeof(struct sockaddr_in))) return -EFAULT;
        ret = net_name(s, op == SC_GETPEERNAME, &ep);
        if (!ret) address_out(out, ep);
        return ret;
    case SC_SEND: case SC_RECV: case SC_SENDTO: case SC_RECVFROM:
        return transfer(file, op == SC_SEND || op == SC_SENDTO, a[1], a[2], a[3], a[4], a[5]);
    case SC_SHUTDOWN: return net_shutdown(s, a[1]);
    case SC_SETSOCKOPT: case SC_GETSOCKOPT: return option(file, op == SC_SETSOCKOPT, a);
    default: return -ENOSYS;
    }
}

int socket_call_user(unsigned op, uint32_t args) {
    static const uint8_t counts[] = {
        [SC_SOCKET] = 3, [SC_BIND] = 3, [SC_CONNECT] = 3, [SC_LISTEN] = 2,
        [SC_ACCEPT] = 3, [SC_GETSOCKNAME] = 3, [SC_GETPEERNAME] = 3,
        [SC_SEND] = 4, [SC_RECV] = 4, [SC_SENDTO] = 6, [SC_RECVFROM] = 6,
        [SC_SHUTDOWN] = 2, [SC_SETSOCKOPT] = 5, [SC_GETSOCKOPT] = 5, [SC_ACCEPT4] = 4
    };
    if (op >= sizeof(counts) || !counts[op]) return -ENOSYS;
    uint32_t a[6] = {0};
    unsigned size = counts[op] * sizeof(*a);
    if (!current_task || !valid(args, size, false)) return -EFAULT;
    memcpy(a, (void *)args, size);
    return socket_call(op, a);
}

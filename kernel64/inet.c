/* Native and Linux IPv4 sockets. Re-enter a pending syscall from
 * the scheduler so waiting for an ARP response never holds the kernel lock. */
#include "files.h"
#include "linux64.h"
#include <net.h>
#include <netinet/in.h>

int socket_retry(struct task *t, struct file *f, int result, unsigned timeout, unsigned flags) {
    if ((result == -EAGAIN || result == -EINPROGRESS) && !(f->flags & O_NONBLOCK) && !(flags & MSG_DONTWAIT)) {
        if (!t->event_retry) t->event_deadline = timeout ? ticks + timeout : UINT64_MAX;
        if (ticks < t->event_deadline) {
            t->event_retry = true;
            block(t, WAIT_EVENT, NULL);
            return 0;
        }
        if (result == -EINPROGRESS) result = -ETIMEDOUT;
    }
    t->event_retry = false;
    return result;
}
int socket_timeout(struct task *t, struct file *f, unsigned level, unsigned option,
                   uintptr_t data, size_t length) {
    if (level != SOL_SOCKET || (option != SO_RCVTIMEO && option != SO_SNDTIMEO))
        return -ENOPROTOOPT;
    uint64_t sec, usec;
    unsigned size = t->proc->linux_abi ? 16 : 8;
    if (length < size || !user_range(t->proc->mm, data, size, false)) return -EFAULT;
    if (size == 16) {
        uint64_t tv[2];
        memcpy(tv, (void *)data, sizeof tv);
        sec = tv[0]; usec = tv[1];
    } else {
        uint32_t tv[2];
        memcpy(tv, (void *)data, sizeof tv);
        sec = tv[0]; usec = tv[1];
    }
    if (sec > 86400 || usec >= 1000000) return -EINVAL;
    *(option == SO_RCVTIMEO ? &f->recv_timeout : &f->send_timeout) =
        sec * HZ + (usec * HZ + 999999) / 1000000;
    return 0;
}
static int transfer_inet(struct task *t, struct file *f, void *data, unsigned len, bool write,
                         unsigned flags, struct endpoint *peer) {
    struct endpoint unused;
    int rc = write ? net_send(f->socket, data, len, peer) :
                     net_recv(f->socket, data, len, peer ? peer : &unused, flags);
    if (rc >= 0) file_changed(f);
    return socket_retry(t, f, rc, write ? f->send_timeout : f->recv_timeout, flags);
}
int socket_io(struct task *t, struct file *f, void *data, unsigned len, bool write, unsigned flags) {
    return transfer_inet(t, f, data, len, write, flags, NULL);
}
static int address_in(struct mm *mm, uintptr_t ptr, unsigned len, struct endpoint *peer) {
    struct sockaddr_in addr;
    if (len < sizeof addr) return -EINVAL;
    if (!user_range(mm, ptr, sizeof addr, false)) return -EFAULT;
    memcpy(&addr, (void *)ptr, sizeof addr);
    if (addr.sin_family != AF_INET) return -EAFNOSUPPORT;
    *peer = (struct endpoint){ntohl(addr.sin_addr.s_addr), ntohs(addr.sin_port)};
    return 0;
}
/* Validate both output ranges before consuming a datagram or accepting a connection. */
struct output { uintptr_t addr, length; unsigned capacity; };
static int prepare(struct mm *mm, struct output *out, uintptr_t addr, uintptr_t length, unsigned size) {
    if (!user_range(mm, length, 4, true)) return -EFAULT;
    unsigned len;
    memcpy(&len, (void *)length, 4);
    if ((int)len < 0) return -EINVAL;
    len = MIN(len, size);
    if (len && !user_range(mm, addr, len, true)) return -EFAULT;
    *out = (struct output){addr, length, len};
    return 0;
}
static void copy_out(struct output out, const void *data, unsigned size) {
    if (out.capacity) memcpy((void *)out.addr, data, out.capacity);
    memcpy((void *)out.length, &size, 4);
}
static void address_out(struct output out, struct endpoint peer) {
    struct sockaddr_in addr = {AF_INET, htons(peer.port), {htonl(peer.ip)}, {0}};
    copy_out(out, &addr, sizeof addr);
}
static int make_socket(struct process *p, int type, int proto, struct net_socket *sock) {
    int fd = vacant(p, 0);
    if (fd < 0) return fd;
    struct file *f = new_file(INET, O_RDWR | (type & SOCK_NONBLOCK));
    if (!f) return -ENOMEM;
    int rc = sock ? 0 : net_open(type & ~(SOCK_CLOEXEC|SOCK_NONBLOCK),proto,&sock);
    if (rc) { drop(f); return rc; }
    f->socket = sock;
    p->cloexec[fd] = !!(type & SOCK_CLOEXEC);
    p->files[fd] = f;
    return fd;
}
long socket_call(struct task *t) {
    struct frame *r=&t->regs;
    struct process *p=t->proc;
    uintptr_t a=r->rbx,b=r->rcx,c=r->rdx,d=0,e=0,last=0;
    int op;
    if (p->linux_abi) {
        a=r->rdi; b=r->rsi; d=r->r10; e=r->r8; last=r->r9;
        switch (r->rax) {
        case LX_socket: op=SC_SOCKET;break;
        case LX_connect: op=SC_CONNECT;break;
        case LX_accept: op=SC_ACCEPT;break;
        case LX_accept4: op=SC_ACCEPT4;break;
        case LX_getsockname: op=SC_GETSOCKNAME;break;
        case LX_getpeername: op=SC_GETPEERNAME;break;
        case LX_getsockopt: op=SC_GETSOCKOPT;break;
        case LX_bind: op=SC_BIND;break;
        case LX_listen: op=SC_LISTEN;break;
        case LX_shutdown: op=SC_SHUTDOWN;break;
        case LX_sendto: op=SC_SENDTO;break;
        case LX_recvfrom: op=SC_RECVFROM;break;
        case LX_setsockopt: op=SC_SETSOCKOPT;break;
        default: return -ENOSYS;
        }
    } else if (r->rax==SYS_SOCKETCALL) {
        op=a;
        unsigned n=(op==SC_SETSOCKOPT || op==SC_GETSOCKOPT) ? 5 :
                   (op==SC_GETSOCKNAME || op==SC_GETPEERNAME) ? 3 :
                   (op==SC_SENDTO || op==SC_RECVFROM) ? 6 : op==SC_SHUTDOWN ? 2 : 0;
        if (!n) return -EOPNOTSUPP;
        uintptr_t args[6]={0};
        if (!user_range(p->mm,b,n*8,false)) return -EFAULT;
        memcpy(args,(void*)b,n*8);
        a=args[0];b=args[1];c=args[2];d=args[3];e=args[4];last=args[5];
    } else {
        switch (r->rax) {
        case SYS_SOCKET: op=SC_SOCKET;break;
        case SYS_CONNECT: op=SC_CONNECT;break;
        case SYS_ACCEPT: op=SC_ACCEPT;break;
        case SYS_BIND: op=SC_BIND;break;
        case SYS_LISTEN: op=SC_LISTEN;break;
        default: return -ENOSYS;
        }
    }
    if (op==SC_SOCKET) return a==AF_INET ? make_socket(p,b,c,NULL) : -EAFNOSUPPORT;
    struct file *f=(unsigned)a<MAX_FD ? p->files[(unsigned)a] : NULL;
    if (!f || !f->socket) return f ? -ENOTSOCK : -EBADF;
    struct output out = {0};
    struct endpoint ep = {0};
    int err;
    if (op==SC_GETSOCKNAME || op==SC_GETPEERNAME) {
        err = prepare(p->mm, &out, b, c, sizeof(struct sockaddr_in));
        if (err) return err;
        err = net_name(f->socket, op==SC_GETPEERNAME, &ep);
        if (!err) address_out(out, ep);
        return err;
    }
    if (op==SC_GETSOCKOPT) {
        if (b!=SOL_SOCKET || (c!=SO_TYPE && c!=SO_ERROR && c!=SO_REUSEADDR)) return -ENOPROTOOPT;
        err = prepare(p->mm, &out, d, e, sizeof(int));
        if (err) return err;
        int value = c==SO_TYPE ? net_type(f->socket) :
                    c==SO_REUSEADDR ? net_reuse(f->socket) : net_error(f->socket);
        copy_out(out, &value, out.capacity);
        return 0;
    }
    if (op==SC_SHUTDOWN) return net_shutdown(f->socket,b);
    if (op==SC_SETSOCKOPT) {
        if (b==SOL_SOCKET && c==SO_REUSEADDR) {
            int value;
            if (e < sizeof value) return -EINVAL;
            if (!user_range(p->mm,d,sizeof value,false)) return -EFAULT;
            memcpy(&value,(void *)d,sizeof value);
            net_set_reuse(f->socket,value!=0);
            return 0;
        }
        return socket_timeout(t, f, b, c, d, e);
    }
    if (op==SC_SENDTO || op==SC_RECVFROM) {
        bool write=op==SC_SENDTO;
        if (e) {
            err = write ? address_in(p->mm, e, last, &ep) :
                          prepare(p->mm, &out, e, last, sizeof(struct sockaddr_in));
            if (err) return err;
        }
        c=MIN(c,65536UL);
        if (!user_range(p->mm,b,c,!write)) return -EFAULT;
        int rc = transfer_inet(t,f,(void *)b,c,write,d,e ? &ep : NULL);
        if (!write && e && rc>=0 && t->state==RUNNING) address_out(out,ep);
        return rc;
    }
    if (op==SC_LISTEN) return net_listen(f->socket,b);
    if (op==SC_ACCEPT || op==SC_ACCEPT4) {
        unsigned flags = op==SC_ACCEPT4 ? d : 0;
        if (flags & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) return -EINVAL;
        if (b && (err=prepare(p->mm,&out,b,c,sizeof(struct sockaddr_in)))) return err;
        struct net_socket *child;
        int rc = net_accept(f->socket,&child);
        if (rc) return socket_retry(t,f,rc,f->recv_timeout,0);
        t->event_retry=false;
        file_changed(f);
        rc = make_socket(p,SOCK_STREAM | flags,0,child);
        if (rc<0) net_close(child);
        else if (b) { net_name(child,true,&ep); address_out(out,ep); }
        return rc;
    }
    err = address_in(p->mm,b,c,&ep);
    if (err) return err;
    if (op==SC_BIND) return net_bind(f->socket,ep);
    int rc = f->connecting ? net_connected(f->socket) : net_connect(f->socket,ep);
    f->connecting = rc == -EINPROGRESS;
    return socket_retry(t,f,rc,f->send_timeout,0);
}

/* Native and Linux connected IPv4 sockets. Re-enter a pending syscall from
 * the scheduler so waiting for an ARP response never holds the kernel lock. */
#include "files.h"
#include "linux64.h"
#include <net.h>
#include <netinet/in.h>

static int retry(struct task *t, struct file *f, int result, unsigned timeout, unsigned flags) {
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
int socket_io(struct task *t, struct file *f, void *data, unsigned len, bool write, unsigned flags) {
    struct endpoint remote;
    int rc = write ? net_send(f->socket, data, len, NULL) : net_recv(f->socket, data, len, &remote, flags);
    return retry(t, f, rc, write ? f->send_timeout : f->recv_timeout, flags);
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
    uintptr_t a=r->rbx,b=r->rcx,c=r->rdx,d=0,e=0;
    int op;
    if (p->linux_abi) {
        a=r->rdi; b=r->rsi; d=r->r10; e=r->r8;
        switch (r->rax) {
        case LX_socket: op=SC_SOCKET;break;
        case LX_connect: op=SC_CONNECT;break;
        case LX_accept: op=SC_ACCEPT;break;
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
        unsigned n=op==SC_SETSOCKOPT ? 5 : (op==SC_SENDTO || op==SC_RECVFROM) ? 6 : op==SC_SHUTDOWN ? 2 : 0;
        if (!n) return -EOPNOTSUPP;
        uintptr_t args[6]={0};
        if (!user_range(p->mm,b,n*8,false)) return -EFAULT;
        memcpy(args,(void*)b,n*8);
        a=args[0];b=args[1];c=args[2];d=args[3];e=args[4];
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
    if (op==SC_SHUTDOWN) return net_shutdown(f->socket,b);
    if (op==SC_SETSOCKOPT) {
        if (b!=SOL_SOCKET || (c!=SO_RCVTIMEO && c!=SO_SNDTIMEO)) return -ENOPROTOOPT;
        uint64_t sec,usec;
        unsigned size=p->linux_abi ? 16 : 8;
        if (e<size || !user_range(p->mm,d,size,false)) return -EFAULT;
        if (size==16) {uint64_t tv[2];memcpy(tv,(void*)d,16);sec=tv[0];usec=tv[1];}
        else {uint32_t tv[2];memcpy(tv,(void*)d,8);sec=tv[0];usec=tv[1];}
        if (sec>86400 || usec>=1000000) return -EINVAL;
        *(c==SO_RCVTIMEO ? &f->recv_timeout : &f->send_timeout)=sec*HZ+(usec*HZ+999999)/1000000;
        return 0;
    }
    if (op==SC_SENDTO || op==SC_RECVFROM) {
        bool write=op==SC_SENDTO;
        if (e) return -EOPNOTSUPP;
        c=MIN(c,65536UL);
        if (!user_range(p->mm,b,c,!write)) return -EFAULT;
        return socket_io(t,f,(void *)b,c,write,d);
    }
    if (op==SC_LISTEN) return net_listen(f->socket,b);
    if (op==SC_ACCEPT) {
        if (b) return -EOPNOTSUPP;
        struct net_socket *child;
        int rc = net_accept(f->socket,&child);
        if (rc) return retry(t,f,rc,f->recv_timeout,0);
        t->event_retry=false;
        rc = make_socket(p,SOCK_STREAM,0,child);
        if (rc<0) net_close(child);
        return rc;
    }
    struct sockaddr_in addr;
    if (c<sizeof(addr) || !user_range(p->mm,b,sizeof(addr),false)) return -EFAULT;
    memcpy(&addr,(void *)b,sizeof(addr));
    if (addr.sin_family!=AF_INET) return -EAFNOSUPPORT;
    struct endpoint ep={ntohl(addr.sin_addr.s_addr),ntohs(addr.sin_port)};
    if (op==SC_BIND) return net_bind(f->socket,ep);
    int rc = f->connecting ? net_connected(f->socket) : net_connect(f->socket,ep);
    f->connecting = rc == -EINPROGRESS;
    return retry(t,f,rc,f->send_timeout,0);
}

/* Native AF_UNIX streams. Listener owns pending accepts. Each endpoint
 * owns its incoming memfds and holds only a weak link to its peer. */
#include "files.h"
#include <sys/socket.h>
#include <sys/mman.h>
#define BACKLOG 8
struct local {
    struct local *peer, *next;
    unsigned uid, backlog, pending, size, count;
    char path[108];
    bool connected;
    struct file *children[BACKLOG], *rights[8];
    uint8_t data[8192];
};
static struct local *bound;
static struct file *endpoint(unsigned uid) {
    struct file *f=new_file(LOCAL,O_RDWR|O_NONBLOCK);
    if (!f) return NULL;
    f->local=kcalloc(1,sizeof(struct local));
    if (!f->local) {drop(f);return NULL;}
    f->local->uid=uid;
    return f;
}
void local_close(struct local *s) {
    if (!s) return;
    if (s->peer) s->peer->peer=NULL;
    struct local **at=&bound;
    while (*at && *at!=s) at=&(*at)->next;
    if (*at) *at=s->next;
    for (unsigned i=0;i<s->pending;i++) drop(s->children[i]);
    for (unsigned i=0;i<s->count;i++) drop(s->rights[i]);
    kfree(s);
}
int local_io(struct local *s,void *data,unsigned n,bool write) {
    if (!s->connected) return -ENOTCONN;
    if (write) {
        struct local *r=s->peer;
        if (!r) return -EPIPE;
        if (n>sizeof(r->data)-r->size) return -EAGAIN;
        memcpy(r->data+r->size,data,n);r->size+=n;
    } else {
        if (!s->size) return s->peer ? -EAGAIN : 0;
        n=MIN(n,s->size);memcpy(data,s->data,n);s->size-=n;
        memmove(s->data,s->data+n,s->size);
    }
    return n;
}
static int install(struct process *p,struct file *f) {
    if (!f) return -ENOMEM;
    int fd=vacant(p,0);
    if (fd<0) {drop(f);return fd;}
    p->files[fd]=f;p->cloexec[fd]=false;
    return fd;
}
static int shared(struct process *p,size_t size) {
    if (!size || size>1024*1024) return -EINVAL;
    struct file *f=new_file(SHARED,O_RDWR);
    if (!f) return -ENOMEM;
    f->pages=kcalloc(UP(size)/PAGE,sizeof(void *));
    if (!f->pages) {drop(f);return -ENOMEM;}
    for (; f->node.size<size; f->node.size+=PAGE) {
        void *page=alloc_user_page();
        if (!page) {drop(f);return -ENOMEM;}
        f->pages[f->node.size/PAGE]=page;
    }
    f->node.size=size;
    return install(p,f);
}
static int take(struct process *p,struct file **q,unsigned *n) {
    if (!*n) return -EAGAIN;
    if (vacant(p,0)<0) return -EMFILE;
    struct file *f=*q;
    memmove(q,q+1,--*n*sizeof(*q));
    return install(p,f);
}
long local_call(struct task *t) {
    struct process *p=t->proc;
    unsigned nr=t->regs.rax,fd=t->regs.rbx;
    uintptr_t arg=t->regs.rcx;
    if (nr==SYS_MEMFD_CREATE) return shared(p,t->regs.rbx);
    if (nr==SYS_SOCKET) {
        if (arg!=SOCK_STREAM || t->regs.rdx) return -EPROTONOSUPPORT;
        return install(p,endpoint(p->uid));
    }
    if (fd>=MAX_FD || !p->files[fd]) return -EBADF;
    struct local *s=p->files[fd]->local;
    if (!s) return -ENOTSOCK;
    if (nr==SYS_SEND_FD) {
        if (!s->peer) return -ENOTCONN;
        if (arg>=MAX_FD || !p->files[arg] || !p->files[arg]->pages) return -EBADF;
        struct local *r=s->peer;
        if (r->count==COUNT(r->rights)) return -EAGAIN;
        r->rights[r->count++]=p->files[arg];p->files[arg]->refs++;
        return 0;
    }
    if (nr==SYS_RECV_FD) return take(p,s->rights,&s->count);
    if (nr==SYS_LISTEN) {
        if (!s->path[0] || !arg) return -EINVAL;
        s->backlog=MIN(arg,BACKLOG);return 0;
    }
    if (nr==SYS_ACCEPT) return s->backlog ? take(p,s->children,&s->pending) : -EINVAL;
    if (s->connected || s->path[0]) return -EINVAL;
    struct sockaddr_un addr={0};
    size_t size=t->regs.rdx;
    if (size<4 || size>sizeof(addr) || !user_range(p->mm,arg,size,false)) return -EINVAL;
    memcpy(&addr,(void*)arg,size);
    if (addr.sun_family!=AF_UNIX || !addr.sun_path[0] || addr.sun_path[107]) return -EINVAL;
    struct local *server=bound;
    while (server && (server->uid!=p->uid || strcmp(server->path,addr.sun_path))) server=server->next;
    if (nr==SYS_BIND) {
        if (server) return -EADDRINUSE;
        strcpy(s->path,addr.sun_path);s->next=bound;bound=s;
        return 0;
    }
    if (nr!=SYS_CONNECT) return -EOPNOTSUPP;
    if (!server || !server->backlog) return -ECONNREFUSED;
    if (server->pending>=server->backlog) return -EAGAIN;
    struct file *child=endpoint(p->uid);
    if (!child) return -ENOMEM;
    server->children[server->pending++]=child;
    child->local->peer=s;s->peer=child->local;s->connected=s->peer->connected=true;
    return 0;
}

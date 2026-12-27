#include "files.h"
#include "linux64.h"
#include <keyboard.h>
#include <usb.h>
#include <net.h>

#define IN 1u
#define OUT 4u
#define ERR 8u
#define HUP 16u
#define INVALID 32u
#define ONESHOT (1u << 30)
#define EDGE (1u << 31)
struct poll_fd {
    int fd;
    uint16_t events, revents;
};
struct ep_event {
    unsigned events;
    uint64_t data;
} __attribute__((packed));
/* Both lists are weak references. Closing the last dup of either file removes
 * the watch, even if a different process inherited the epoll instance. */
struct watch {
    struct file *owner, *file;
    struct watch *next, *link;
    int fd;
    struct ep_event ev;
    unsigned seen;
    bool disabled;
};
static void remove_watch(struct watch *w) {
    struct watch **p = &w->owner->watches;
    while (*p != w)
        p = &(*p)->next;
    *p = w->next;
    p = &w->file->observed;
    while (*p != w)
        p = &(*p)->link;
    *p = w->link;
    kfree(w);
}
void forget_watches(struct file *f) {
    while (f->watches)
        remove_watch(f->watches);
    while (f->observed)
        remove_watch(f->observed);
}
static struct file *get_file(struct process *p, unsigned fd) {
    return fd < MAX_FD ? p->files[fd] : NULL;
}
static unsigned ready(struct task *t, struct file *f) {
    struct process *p = t ? t->proc : NULL;
    if (!f) return INVALID;
    if (f->kind == TIMERFD || f->kind == SIGNALFD) return source_ready(t, f) ? IN : 0;
    if (f->kind == EVENTFD) return (f->counter ? IN : 0) | (f->counter < UINT64_MAX - 1 ? OUT : 0);
    if (f->kind == INET) return net_ready(f->socket);
    if (f->kind == LOCAL) return local_ready(f->local);
    if (f->kind == PTY_MASTER || f->kind == PTY_SLAVE) return pty_ready(f);
    if (f->pipe) {
        struct pipe_buf *q = f->pipe;
        if ((f->flags & 3) == O_RDONLY) return (q->size ? IN : 0) | (!q->writers ? HUP : 0);
        return (q->size < PIPE_CAP ? OUT : 0) | (!q->readers ? ERR : 0);
    }
    if (f->kind == TTY) {
        usb_poll();
        if (display_active()) return OUT | (display_readable(f) ? IN : 0);
        return OUT | (keyboard_pending() || (p && p->tty_pending) ? IN : 0);
    }
    if (f->kind == EPOLL) {
        for (struct watch *w = f->watches; w; w = w->next)
            if (!w->disabled && (ready(t, w->file) & (w->ev.events | ERR | HUP) & ~w->seen)) return IN;
        return 0;
    }
    return IN | OUT;
}
void file_changed(struct file *f) {
    for (struct watch *w = f->observed; w; w = w->link)
        w->seen &= ready(NULL, f);
    wake(WAIT_EVENT, NULL);
}
static int control(struct task *t, struct file *ep, int op, int fd, uintptr_t arg) {
    struct file *f = get_file(t->proc, fd);
    if (!ep || !f) return -EBADF;
    if (ep->kind != EPOLL || ep == f || op < 1 || op > 3) return -EINVAL;
    if (f->kind != PIPE && f->kind != TTY && f->kind != PTY_MASTER && f->kind != PTY_SLAVE && f->kind != LOCAL && f->kind != INET &&
        f->kind != EVENTFD && f->kind != TIMERFD && f->kind != SIGNALFD) return -EPERM;
    struct watch *w = ep->watches;
    while (w && (w->file != f || w->fd != fd))
        w = w->next;
    if (w && op == 1) return -EEXIST;
    if (!w && op != 1) return -ENOENT;
    if (op == 2) {
        remove_watch(w);
        return 0;
    }
    if (!user_range(t->proc->mm, arg, sizeof(w->ev), false)) return -EFAULT;
    if (!w) {
        w = kcalloc(1, sizeof(*w));
        if (!w) return -ENOMEM;
        w->owner = ep;
        w->file = f;
        w->fd = fd;
        w->next = ep->watches;
        ep->watches = w;
        w->link = f->observed;
        f->observed = w;
    }
    memcpy(&w->ev, (void *)arg, sizeof(w->ev));
    w->seen = 0;
    w->disabled = false;
    wake(WAIT_EVENT, NULL);
    return 0;
}
static int scan_epoll(struct task *t, struct file *ep, uintptr_t ptr, int max) {
    if (!ep) return -EBADF;
    if (ep->kind != EPOLL || max <= 0) return -EINVAL;
    max = MIN(max, MAX_FD);
    if (!user_range(t->proc->mm, ptr, sizeof(struct ep_event) * max, true)) return -EFAULT;
    int count = 0;
    struct watch *last = NULL;
    for (struct watch *w = ep->watches; w && count < max; w = w->next) {
        if (w->disabled) continue;
        unsigned mask = ready(t, w->file) & (w->ev.events | HUP | ERR);
        struct ep_event e = {mask & ~w->seen, w->ev.data};
        if (w->ev.events & EDGE) w->seen = mask;
        if (!e.events) continue;
        if (w->ev.events & ONESHOT) w->disabled = true;
        memcpy((void *)(ptr + count * sizeof(e)), &e, sizeof(e));
        last = w;
        count++;
    }
    if (last && last->next) {
        struct watch *tail = last->next;
        while (tail->next)
            tail = tail->next;
        tail->next = ep->watches;
        ep->watches = last->next;
        last->next = NULL;
    }
    return count;
}
static int scan_poll(struct task *t, uintptr_t ptr, unsigned n) {
    if (n > MAX_FD) return -EINVAL;
    if (!user_range(t->proc->mm, ptr, n * sizeof(struct poll_fd), true)) return -EFAULT;
    struct poll_fd *fds = (void *)ptr;
    int count = 0;
    for (unsigned i = 0; i < n; i++) {
        int fd = fds[i].fd;
        fds[i].revents =
            fd < 0 ? 0 : ready(t, get_file(t->proc, fd)) & (fds[i].events | HUP | ERR | INVALID);
        if (fds[i].revents) count++;
    }
    return count;
}
static int scan_select(struct task *t, unsigned n, bool expired) {
    if (n > MAX_FD) return -EINVAL;
    uintptr_t set[] = {t->regs.rsi, t->regs.rdx, t->regs.r10};
    unsigned masks[] = {IN | HUP | ERR, OUT | ERR, 2};
    unsigned bytes = (n + 63) / 64 * 8;
    uint64_t result[3][MAX_FD / 64] = {0};
    int count = 0;
    for (unsigned k = 0; k < 3; k++) {
        if (!set[k]) continue;
        if (!user_range(t->proc->mm, set[k], bytes, true)) return -EFAULT;
        for (unsigned fd = 0; fd < n; fd++) {
            uint64_t bit = 1UL << (fd % 64);
            if (!(((uint64_t *)set[k])[fd / 64] & bit)) continue;
            unsigned flags = ready(t, get_file(t->proc, fd));
            if (flags & INVALID) return -EBADF;
            if (flags & masks[k]) {
                result[k][fd / 64] |= bit;
                count++;
            }
        }
    }
    if (count || expired)
        for (unsigned k = 0; k < 3; k++)
            if (set[k]) memcpy((void *)set[k], result[k], bytes);
    return count;
}
long events(struct task *t) {
    struct frame *r = &t->regs;
    struct process *p = t->proc;
    struct file *ep = get_file(p, r->rdi);
    uint64_t nr = r->rax, delay = UINT64_MAX;
    if (nr == LX_epoll_create || nr == LX_epoll_create1) {
        if (nr == LX_epoll_create ? (int)r->rdi <= 0 : (r->rdi & ~O_CLOEXEC) != 0) return -EINVAL;
        int fd = vacant(p, 0);
        if (fd < 0) return fd;
        if (!(p->files[fd] = new_file(EPOLL, O_RDWR))) return -ENOMEM;
        p->cloexec[fd] = nr == LX_epoll_create1 && r->rdi;
        return fd;
    }
    if (nr == LX_epoll_ctl) return control(t, ep, r->rsi, r->rdx, r->r10);
    bool sel = nr == LX_select || nr == LX_pselect6, poll = nr == LX_poll || nr == LX_ppoll;
    if (!t->event_retry) {
        if (sel || nr == LX_ppoll || nr == LX_epoll_pwait2) {
            uintptr_t ts = sel ? r->r8 : poll ? r->rdx : r->r10;
            if (ts) {
                int err = timeout_ticks(t, ts, nr == LX_select, &delay);
                if (err) return err;
            }
        } else {
            int ms = poll ? r->rdx : r->r10;
            if (ms >= 0) delay = ((uint64_t)ms * HZ + 999) / 1000;
        }
        t->event_deadline = delay == UINT64_MAX ? delay : ticks + delay;
        uintptr_t mask = 0, size = 0;
        if (nr == LX_pselect6 && r->r9) {
            if (!user_range(p->mm, r->r9, 16, false)) return -EFAULT;
            mask = *(uintptr_t *)r->r9;
            size = *((uintptr_t *)r->r9 + 1);
        } else if (nr == LX_ppoll) {
            mask = r->r10;
            size = r->r8;
        } else if (nr == LX_epoll_pwait || nr == LX_epoll_pwait2) {
            mask = r->r8;
            size = r->r9;
        }
        if (mask) {
            if (size != 8) return -EINVAL;
            if (!user_range(p->mm, mask, 8, false)) return -EFAULT;
            t->saved_mask = t->blocked;
            t->restore_mask = true;
            t->blocked = *(uint64_t *)mask & ~((1UL << 8) | (1UL << 18));
        }
    }
    bool expired = ticks >= t->event_deadline;
    int result = sel    ? scan_select(t, r->rdi, expired)
                 : poll ? scan_poll(t, r->rdi, r->rsi)
                        : scan_epoll(t, ep, r->rsi, r->rdx);
    t->event_retry = false;
    if (!result && !expired) {
        if (t->pending & ~t->blocked) return -EINTR;
        t->event_retry = true;
        block(t, WAIT_EVENT, NULL);
    } else if (t->restore_mask) {
        t->blocked = t->saved_mask;
        t->restore_mask = false;
    }
    return result;
}

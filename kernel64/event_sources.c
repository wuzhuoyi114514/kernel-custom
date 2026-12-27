/* Timer and signal file descriptors use the same readiness test for reads,
 * poll, select and epoll. WAIT_EVENT sleepers recheck once per PIT tick. */
#include "files.h"
#include "linux64.h"

static uint64_t now(struct file *f) {
    return f->realtime ? realtime_ticks() : ticks;
}
bool source_ready(struct task *t, struct file *f) {
    if (f->kind == SIGNALFD) return t && (t->pending & f->mask);
    return f->expires && now(f) >= f->expires;
}
static void snapshot(struct file *f, uintptr_t ptr) {
    uint64_t clock = now(f);
    uint64_t left = f->expires > clock ? f->expires - clock : 0;
    if (f->expires && !left && f->period)
        left = f->period - (clock - f->expires) % f->period;
    uint64_t spec[] = {f->period / HZ, f->period % HZ * (1000000000 / HZ),
                       left / HZ, left % HZ * (1000000000 / HZ)};
    memcpy((void *)ptr, spec, sizeof(spec));
}
long source_op(struct task *t, struct file *f) {
    struct frame *r = &t->regs;
    struct process *p = t->proc;
    bool signal = r->rax == LX_signalfd4 || r->rax == LX_signalfd;
    unsigned flags = r->rax == LX_signalfd ? 0 : signal ? r->r10 : r->rsi;
    if (!signal && r->rax != LX_timerfd_create) {
        if (!f) return -EBADF;
        if (f->kind != TIMERFD) return -EINVAL;
        if (r->rax == LX_timerfd_gettime) {
            if (!user_range(p->mm, r->rsi, 32, true)) return -EFAULT;
            snapshot(f, r->rsi);
            return 0;
        }
        if (flags & ~1u) return -EINVAL;
        uint64_t period, value;
        int rc = timeout_ticks(t, r->rdx, false, &period);
        if (!rc) rc = timeout_ticks(t, r->rdx + 16, false, &value);
        if (rc) return rc;
        if (r->r10) {
            if (!user_range(p->mm, r->r10, 32, true)) return -EFAULT;
            snapshot(f, r->r10);
        }
        f->period = period;
        f->expires = value && !(flags & 1) ? value + now(f) : value;
        file_changed(f);
        return 0;
    }
    if (flags & ~(O_NONBLOCK | O_CLOEXEC)) return -EINVAL;
    uint64_t mask = 0;
    if (signal) {
        if (r->rdx != 8) return -EINVAL;
        if (!user_range(p->mm, r->rsi, 8, false)) return -EFAULT;
        memcpy(&mask, (void *)r->rsi, 8);
        mask &= ~((1UL << 8) | (1UL << 18));
        if ((int)r->rdi != -1) {
            if (!f) return -EBADF;
            if (f->kind != SIGNALFD) return -EINVAL;
            f->mask = mask;
            file_changed(f);
            return (int)r->rdi;
        }
    } else if (r->rdi != 0 && r->rdi != 1 && r->rdi != 7) return -EINVAL;
    int fd = vacant(p, 0);
    if (fd < 0) return fd;
    f = new_file(signal ? SIGNALFD : TIMERFD, O_RDONLY | (flags & O_NONBLOCK));
    if (!f) return -ENOMEM;
    if (signal) f->mask = mask;
    else f->realtime = !r->rdi;
    p->files[fd] = f;
    p->cloexec[fd] = !!(flags & O_CLOEXEC);
    return fd;
}
int source_read(struct task *t, struct file *f, uintptr_t addr, unsigned n) {
    unsigned size = f->kind == SIGNALFD ? 128 : 8;
    if (n < size) return -EINVAL;
    if (!user_range(t->proc->mm, addr, size, true)) return -EFAULT;
    if (!source_ready(t, f)) {
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        if (t->pending & ~t->blocked) return -EINTR;
        block(t, WAIT_EVENT, NULL);
        return 0;
    }
    if (f->kind == SIGNALFD) {
        unsigned bit = __builtin_ctzl(t->pending & f->mask);
        uint32_t info[32] = {[0] = bit + 1, [3] = t->sender};
        memcpy((void *)addr, info, sizeof(info));
        t->pending &= ~(1UL << bit);
    } else {
        uint64_t count = 1;
        if (f->period) count += (now(f) - f->expires) / f->period;
        f->expires = f->period ? f->expires + count * f->period : 0;
        memcpy((void *)addr, &count, sizeof(count));
    }
    file_changed(f);
    return size;
}

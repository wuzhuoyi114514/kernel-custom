#include "kernel.h"
#include "linux64.h"

#define BIT(sig) (1UL << ((sig) - 1))
#define UNMASKABLE (BIT(9) | BIT(19))
#define DEFAULT_IGNORE (BIT(17) | BIT(18) | BIT(23) | BIT(28))
#define SA_ONSTACK 0x08000000
#define SA_RESTART 0x10000000
#define SA_NODEFER 0x40000000
#define SA_RESETHAND 0x80000000

/* x86-64 UAPI sigcontext and the kernel-sized (one-word sigset) ucontext. */
struct context {
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15, di, si, bp, bx, dx, ax, cx, sp, ip, flags;
    uint16_t cs, gs, fs, ss;
    uint64_t error, trap, mask, cr2, fp, reserved[8];
};
struct sig_frame {
    uint64_t ret, flags, link;
    struct sig_stack stack;
    struct context ctx;
    uint64_t mask;
    struct {
        int signo, err, code, pad;
        uint64_t value;
        char rest[104];
    } info;
};
_Static_assert(offsetof(struct sig_frame, info) == 312, "rt_sigframe layout");

static bool ignored(struct task *t, int sig) {
    uintptr_t h = t->proc->actions[sig - 1].handler;
    return h == 1 || (!h && (BIT(sig) & DEFAULT_IGNORE));
}
void send_signal(struct task *t, int sig, int sender) {
    if (!t || t->state == ZOMBIE || !sig || sig > 64) return;
    if ((sig == 18 || sig == 9) && t->state == STOPPED) resume_task(t, t->regs.rax);
    if (sig == 18) t->pending &= ~BIT(19);
    if (!t->fault_signal && ignored(t, sig)) return;
    t->pending |= BIT(sig);
    t->sender = sender;
    if (t->blocked & BIT(sig)) return;
    switch (t->state) {
    case WAIT_INPUT:
    case WAIT_CHILD:
    case WAIT_PIPE:
    case WAIT_EVENT:
        if (t->state != WAIT_EVENT && (t->proc->actions[sig - 1].flags & SA_RESTART)) {
            resume_task(t, t->regs.rax);
            break;
        }
        t->regs.rip += 2;
        t->event_retry = false;
        resume_task(t, -EINTR);
        break;
    case WAIT_FUTEX:
    case SLEEPING:
    case WAIT_SIGNAL:
        resume_task(t, -EINTR);
        break;
    default:
        break;
    }
}
void notify_process(int pid, int sig, int sender) {
    struct task *target = NULL;
    for (unsigned i = 0; i < MAX_TASKS; i++) {
        struct task *s = tasks[i];
        if (!s || s->proc->pid != pid || s->state == ZOMBIE) continue;
        target = s;
        if (!(s->blocked & BIT(sig))) break;
    }
    send_signal(target, sig, sender);
}
static bool on_alt(struct task *t) {
    return t->regs.rsp - t->altstack.base < t->altstack.size;
}
int deliver_signal(struct task *t) {
    uint64_t pending = t->pending & ~t->blocked;
    if (!pending && !t->fault_signal) return 0;
    int sig = t->fault_signal ? t->fault_signal : __builtin_ctzl(pending) + 1;
    bool faulted = t->fault_signal != 0;
    t->fault_signal = 0;
    t->pending &= ~BIT(sig);
    if (faulted && (ignored(t, sig) || (t->blocked & BIT(sig)))) return sig;
    if (ignored(t, sig)) return 0;
    /* An I/O wakeup may have placed the waiter on the ready queue just
     * before a signal arrived. Never restart an interrupted poll timeout. */
    if (t->event_retry) {
        t->regs.rip += 2;
        t->regs.rax = -EINTR;
        t->event_retry = false;
    }
    struct sig_action *act = &t->proc->actions[sig - 1];
    struct frame *r = &t->regs;
    if (!act->handler) {
        if (sig >= 19 && sig <= 22) {
            t->state = STOPPED;
            return 0;
        }
        if (faulted)
            print("Linux signal=%u %s rip=%x address=%x error=%x\n", (uint64_t)sig, t->proc->name,
                  r->rip, t->fault_address, r->error);
        return sig;
    }
    uintptr_t top = r->rsp - 128; /* preserve the ABI red zone */
    if ((act->flags & SA_ONSTACK) && t->altstack.size && !on_alt(t))
        top = t->altstack.base + t->altstack.size;
    uintptr_t fp = (top - sizeof(t->fp)) & ~63UL;
    uintptr_t sp = ((fp - sizeof(struct sig_frame)) & ~15UL) - 8;
    struct mm *m = t->proc->mm;
    if (!executable(m, act->handler) || !executable(m, act->restorer) ||
        !user_range(m, sp, top - sp, true))
        return 11;
    struct sig_frame f = {.ret = act->restorer,
                          .flags = 2,
                          .stack = t->altstack,
                          .mask = t->restore_mask ? t->saved_mask : t->blocked};
    f.stack.flags = on_alt(t) ? 1 : t->altstack.size ? 0 : 2;
    f.ctx = (struct context){
        r->r8,  r->r9,  r->r10, r->r11, r->r12,   r->r13,    r->r14, r->r15,           r->rdi,
        r->rsi, r->rbp, r->rbx, r->rdx, r->rax,   r->rcx,    r->rsp, r->rip,           r->flags,
        0x23,   0,      0,      0x1b,   r->error, r->vector, f.mask, t->fault_address, fp,
        {0}};
    f.info.signo = sig;
    f.info.code = faulted ? (r->error & 1 ? 2 : 1) : 0;
    f.info.value = faulted ? t->fault_address : (unsigned)t->sender;
    memcpy((void *)sp, &f, sizeof(f));
    memcpy((void *)fp, t->fp, sizeof(t->fp));
    t->restore_mask = false;
    t->blocked =
        (t->blocked | act->mask | ((act->flags & SA_NODEFER) ? 0 : BIT(sig))) & ~UNMASKABLE;
    r->rsp = sp;
    r->rip = act->handler;
    r->rdi = sig;
    r->rax = 0;
    r->rsi = sp + offsetof(struct sig_frame, info);
    r->rdx = sp + 8;
    r->flags = 0x202;
    if (act->flags & SA_RESETHAND) act->handler = 0;
    return 0;
}
static long sigreturn(struct task *t) {
    struct sig_frame f;
    uintptr_t sp = t->regs.rsp - 8;
    if (!user_range(t->proc->mm, sp, sizeof(f), false)) return -EFAULT;
    memcpy(&f, (void *)sp, sizeof(f));
    struct context *c = &f.ctx;
    if (c->ip >= USER_END || c->sp >= USER_END) return -EFAULT;
    if (c->fp) {
        if (!user_range(t->proc->mm, c->fp, sizeof(t->fp), false)) return -EFAULT;
        memcpy(t->fp, (void *)c->fp, sizeof(t->fp));
        /* Reserved MXCSR bits must never cause #GP in the kernel FXRSTOR. */
        t->fp[26] = t->fp[27] = 0;
        t->fp[24] &= ~0x40;
    }
    t->blocked = f.mask & ~UNMASKABLE;
    t->regs = (struct frame){c->r15,     c->r14, c->r13, c->r12, c->r11,
                             c->r10,     c->r9,  c->r8,  c->di,  c->si,
                             c->bp,      c->dx,  c->cx,  c->bx,  c->ax,
                             LINUX_CALL, 0,      c->ip,  0x23,   (c->flags & 0x40cd5) | 0x202,
                             c->sp,      0x1b};
    return c->ax;
}
bool may_signal(const struct process *from, const struct process *to, int sig) {
    return !from->uid || from->ruid == to->ruid || from->ruid == to->suid ||
           from->uid == to->ruid || from->uid == to->suid ||
           (sig == 18 && from->sid == to->sid);
}
static int kill_linux(struct task *t) {
    struct frame *r = &t->regs;
    bool group = r->rax == LX_kill, exact = r->rax == LX_tgkill;
    int id = exact ? r->rsi : r->rdi, sig = exact ? r->rdx : r->rsi;
    if (sig < 0 || sig > 64) return -EINVAL;
    int result = -3;
    for (unsigned i = 0; i < MAX_TASKS; i++) {
        struct task *s = tasks[i];
        if (!s) continue;
        struct process *p = s->proc;
        if (p->pid == 1 && sig) continue;
        if (group) {
            if (p->pid != s->tid || (id > 0 && p->pid != id) || (!id && p->pgid != t->proc->pgid) ||
                (id < -1 && (unsigned)p->pgid != 0u - (unsigned)id) ||
                (id == -1 && (p->pid == 1 || p == t->proc)))
                continue;
            if (!may_signal(t->proc, p, sig)) {
                if (result) result = -1;
                continue;
            }
            if (sig) notify_process(p->pid, sig, t->proc->pid);
        } else {
            if (s->tid != id || (exact && p->pid != (int)r->rdi)) continue;
            if (!may_signal(t->proc, p, sig)) return -EPERM;
            if (sig) send_signal(s, sig, t->proc->pid);
        }
        result = 0;
    }
    return result;
}
long linux_signal(struct task *t) {
    struct frame *r = &t->regs;
    struct process *p = t->proc;
    uintptr_t a = r->rdi, b = r->rsi, c = r->rdx;
    uint64_t mask = 0;
    switch (r->rax) {
    case LX_rt_sigaction: {
        if (!a || a > 64 || r->r10 != 8 || (b && (BIT(a) & UNMASKABLE))) return -EINVAL;
        struct sig_action action;
        if (b) {
            if (!user_range(p->mm, b, sizeof(action), false)) return -EFAULT;
            memcpy(&action, (void *)b, sizeof(action));
        }
        if (c) {
            if (!user_range(p->mm, c, sizeof(action), true)) return -EFAULT;
            memcpy((void *)c, &p->actions[a - 1], sizeof(action));
        }
        if (b) {
            p->actions[a - 1] = action;
            if (ignored(t, a))
                for (unsigned i = 0; i < MAX_TASKS; i++)
                    if (tasks[i] && tasks[i]->proc == p) tasks[i]->pending &= ~BIT(a);
        }
        return 0;
    }
    case LX_rt_sigprocmask:
        if (r->r10 != 8 || (b && a > 2)) return -EINVAL;
        if (b) {
            if (!user_range(p->mm, b, 8, false)) return -EFAULT;
            memcpy(&mask, (void *)b, 8);
        }
        if (c) {
            if (!user_range(p->mm, c, 8, true)) return -EFAULT;
            memcpy((void *)c, &t->blocked, 8);
        }
        if (b)
            t->blocked = (a == 0   ? t->blocked | mask
                          : a == 1 ? t->blocked & ~mask
                                   : mask) &
                         ~UNMASKABLE;
        return 0;
    case LX_rt_sigpending:
        if (b != 8) return -EINVAL;
        if (!user_range(p->mm, a, 8, true)) return -EFAULT;
        *(uint64_t *)a = t->pending & t->blocked;
        return 0;
    case LX_sigaltstack: {
        struct sig_stack stack = t->altstack;
        if (a) {
            if (on_alt(t)) return -1;
            if (!user_range(p->mm, a, sizeof(stack), false)) return -EFAULT;
            memcpy(&stack, (void *)a, sizeof(stack));
            stack.flags = (unsigned)stack.flags;
            if (stack.flags == 2)
                stack = (struct sig_stack){0};
            else if (stack.flags || stack.size < 2048 || stack.base >= USER_END ||
                     stack.size > USER_END - stack.base)
                return -EINVAL;
        }
        if (b) {
            if (!user_range(p->mm, b, sizeof(stack), true)) return -EFAULT;
            struct sig_stack old = t->altstack;
            old.flags = on_alt(t) ? 1 : old.size ? 0 : 2;
            memcpy((void *)b, &old, sizeof(old));
        }
        t->altstack = stack;
        return 0;
    }
    case LX_rt_sigsuspend:
        if (b != 8) return -EINVAL;
        if (!user_range(p->mm, a, 8, false)) return -EFAULT;
        t->saved_mask = t->blocked;
        t->restore_mask = true;
        t->blocked = *(uint64_t *)a & ~UNMASKABLE;
        /* fall through */
    case LX_pause:
        if (!(t->pending & ~t->blocked)) t->state = WAIT_SIGNAL;
        return -EINTR;
    case LX_alarm: {
        uint64_t old = p->alarm > ticks ? (p->alarm - ticks + HZ - 1) / HZ : 0;
        p->alarm = (unsigned)a ? ticks + (uint64_t)(unsigned)a * HZ : 0;
        return old;
    }
    case LX_rt_sigreturn:
        return sigreturn(t);
    default:
        return kill_linux(t);
    }
}

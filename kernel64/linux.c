/* Linux x86-64 SYSCALL ABI. Arguments are in DI, SI, DX, R10, R8 and R9. */
#include "kernel.h"
#include "linux64.h"
#include <rtc.h>

#define NS_PER_TICK (1000000000UL / HZ)
uint64_t realtime_ticks(void) {
    static uint64_t base;
    if (!base) base = (uint64_t)rtc_get_epoch() * HZ - ticks;
    return base + ticks;
}
long timeout_ticks(struct task *t, uintptr_t ptr, bool usec, uint64_t *result) {
    uint64_t ts[2];
    if (!user_range(t->proc->mm, ptr, sizeof(ts), false)) return -EFAULT;
    memcpy(ts, (void *)ptr, sizeof(ts));
    if (ts[0] > INT64_MAX / HZ || ts[1] >= (usec ? 1000000UL : 1000000000UL)) return -EINVAL;
    if (usec) ts[1] *= 1000;
    *result = ts[0] * HZ + (ts[1] + NS_PER_TICK - 1) / NS_PER_TICK;
    return 0;
}
/* Prefer the CPU generator. TCG models without it have only a best-effort
 * timing seed for libc startup, not a cryptographically secure entropy pool. */
void random_bytes(void *ptr, size_t n) {
    static uint64_t state;
    unsigned a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1));
    while (n) {
        uint64_t x;
        bool ok = false;
        if (c & (1u << 30)) __asm__ volatile("rdrand %0; setc %1" : "=r"(x), "=qm"(ok)::"cc");
        if (!ok) {
            __asm__ volatile("rdtsc" : "=a"(a), "=d"(d));
            x = state ^ ((uint64_t)d << 32) ^ a;
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            state = x;
        }
        size_t len = MIN(n, sizeof(x));
        memcpy(ptr, &x, len);
        ptr = (char *)ptr + len;
        n -= len;
    }
}
static long copyout(struct task *t, uintptr_t addr, const void *data, size_t count) {
    if (!user_range(t->proc->mm, addr, count, true)) return -EFAULT;
    memcpy((void *)addr, data, count);
    return 0;
}
long futex_wake(struct task *t, uintptr_t addr, unsigned count, unsigned bits) {
    unsigned woken = 0;
    for (unsigned i = 0; i < MAX_TASKS && woken < count; i++) {
        struct task *s = tasks[i];
        if (s && s->proc == t->proc && s->state == WAIT_FUTEX && s->channel == (void *)addr &&
            (s->futex_bits & bits)) {
            resume_task(s, 0);
            woken++;
        }
    }
    return woken;
}
/* Linux robust mutexes link a node inside each held lock. Walk a bounded
 * list on exit, checking ownership atomically before notifying one waiter. */
struct robust_head {
    uintptr_t first, offset, pending;
};
static void owner_died(struct task *t, uintptr_t addr) {
    if (addr % 4 || !user_range(t->proc->mm, addr, 4, true)) return;
    unsigned *word = (void *)addr;
    unsigned old = __atomic_load_n(word, __ATOMIC_ACQUIRE);
    while ((old & 0x3fffffff) == (unsigned)t->tid) {
        unsigned next = (old & 0x80000000) | 0x40000000;
        if (__atomic_compare_exchange_n(word, &old, next, false, __ATOMIC_RELEASE,
                                        __ATOMIC_RELAXED)) {
            if (old & 0x80000000) futex_wake(t, addr, 1, ~0u);
            break;
        }
    }
}
void robust_exit(struct task *t) {
    struct robust_head head;
    if (!t->robust || !user_range(t->proc->mm, t->robust, sizeof(head), false)) return;
    memcpy(&head, (void *)t->robust, sizeof(head));
    uintptr_t node = head.first;
    for (unsigned i = 0; i < 2048 && node != t->robust; i++) {
        if (node % 8 || !user_range(t->proc->mm, node, 8, false)) break;
        uintptr_t next = *(uintptr_t *)node;
        if (node != head.pending) owner_died(t, node + head.offset);
        node = next;
    }
    if (head.pending && !(head.pending % 8)) owner_died(t, head.pending + head.offset);
}
static long futex(struct task *t) {
    struct frame *r = &t->regs;
    unsigned op = r->rsi & ~(128 | 256), bits = (op == 9 || op == 10) ? (unsigned)r->r9 : ~0u;
    if (r->rdi % 4 || !bits) return -EINVAL;
    if (!user_range(t->proc->mm, r->rdi, 4, false)) return -EFAULT;
    if (op == 1 || op == 10) return futex_wake(t, r->rdi, r->rdx, bits);
    if (op != 0 && op != 9) return -ENOSYS;
    /* The check and queue insertion are serialized with all wakeups. */
    if (__atomic_load_n((unsigned *)r->rdi, __ATOMIC_SEQ_CST) != (unsigned)r->rdx) return -EAGAIN;
    t->deadline = 0;
    if (r->r10) {
        uint64_t delay;
        int err = timeout_ticks(t, r->r10, false, &delay);
        if (err) return err;
        uint64_t now = op == 0 ? 0 : (r->rsi & 256) ? realtime_ticks() : ticks;
        if (delay <= now) return -ETIMEDOUT;
        t->deadline = ticks + delay - now;
    }
    t->channel = (void *)r->rdi;
    t->futex_bits = bits;
    t->state = WAIT_FUTEX;
    return 0;
}
static long limits(struct task *t, unsigned resource, uintptr_t set, uintptr_t get) {
    if (resource >= 16) return -EINVAL;
    uint64_t value[2] = {UINT64_MAX, UINT64_MAX};
    if (resource == 3) value[0] = value[1] = STACK_SIZE;
    if (resource == 6) value[0] = value[1] = MAX_TASKS;
    if (resource == 7) value[0] = value[1] = MAX_FD;
    if (set) return -1;
    return get ? copyout(t, get, value, sizeof(value)) : 0;
}
/* Credentials belong to the process. The kernel lock publishes a complete
 * change to every thread before another syscall can observe it. */
static long set_ids(struct process *p, unsigned op, unsigned a, unsigned b, unsigned c) {
    bool user = op == LX_setuid || op == LX_setreuid || op == LX_setresuid;
    unsigned *real = user ? &p->ruid : &p->rgid;
    unsigned *effective = user ? &p->uid : &p->gid;
    unsigned *saved = user ? &p->suid : &p->sgid;
    unsigned nr = *real, ne = *effective, ns = *saved;
    bool root = !p->uid;
    if (op == LX_setuid || op == LX_setgid) {
        if (a > 65534) return -EINVAL;
        if (root) nr = ne = ns = a;
        else {
            if (a != nr && a != ns) return -EPERM;
            ne = a;
        }
    } else {
        bool res = op == LX_setresuid || op == LX_setresgid;
        if ((a != ~0u && a > 65534) || (b != ~0u && b > 65534) ||
            (res && c != ~0u && c > 65534)) return -EINVAL;
        if (!root) {
            if (a != ~0u && a != nr && a != ne && (!res || a != ns)) return -EPERM;
            if (b != ~0u && b != nr && b != ne && b != ns) return -EPERM;
            if (res && c != ~0u && c != nr && c != ne && c != ns) return -EPERM;
        }
        if (a != ~0u) nr = a;
        if (b != ~0u) ne = b;
        if (res) {
            if (c != ~0u) ns = c;
        } else if (a != ~0u || (b != ~0u && b != *real)) ns = ne;
    }
    if (user && p->parent == 1 && !p->login_session) p->login_session = p->pid;
    *real = nr;
    *effective = ne;
    *saved = ns;
    return 0;
}
long linux_call(struct task *t) {
    const struct frame *r = &t->regs;
    struct process *p = t->proc;
    uintptr_t a = r->rdi, b = r->rsi, c = r->rdx;
    switch (r->rax) {
    case LX_mmap:
    case LX_msync:
    case LX_mprotect:
    case LX_munmap:
    case LX_brk:
    case LX_madvise:
        return linux_vm(t);
    case LX_getpid:
        return p->pid;
    case LX_getppid:
        return p->parent;
    case LX_gettid:
        return t->tid;
    case LX_setuid:
    case LX_setgid:
    case LX_setreuid:
    case LX_setregid:
    case LX_setresuid:
    case LX_setresgid:
        return set_ids(p, r->rax, a, b, c);
    case LX_getuid:
        return p->ruid;
    case LX_geteuid:
        return p->uid;
    case LX_getgid:
        return p->rgid;
    case LX_getegid:
        return p->gid;
    case LX_getgroups: {
        int count = (int)a;
        if (count < 0 || (count && (unsigned)count < p->ngroups)) return -EINVAL;
        if (count && p->ngroups && copyout(t, b, p->groups, p->ngroups * sizeof(unsigned)))
            return -EFAULT;
        return p->ngroups;
    }
    case LX_setgroups: {
        if (p->uid) return -EPERM;
        if (a > MAX_GROUPS) return -EINVAL;
        unsigned groups[MAX_GROUPS];
        if (a) {
            if (!user_range(p->mm, b, a * sizeof(unsigned), false)) return -EFAULT;
            memcpy(groups, (void *)b, a * sizeof(unsigned));
            for (unsigned i = 0; i < a; i++)
                if (groups[i] > 65534) return -EINVAL;
            memcpy(p->groups, groups, a * sizeof(unsigned));
        }
        p->ngroups = a;
        return 0;
    }
    case LX_getresuid: {
        unsigned ids[] = {p->ruid, p->uid, p->suid};
        return copyout(t, a, &ids[0], 4) || copyout(t, b, &ids[1], 4) ||
               copyout(t, c, &ids[2], 4) ? -EFAULT : 0;
    }
    case LX_getresgid: {
        unsigned ids[] = {p->rgid, p->gid, p->sgid};
        return copyout(t, a, &ids[0], 4) || copyout(t, b, &ids[1], 4) ||
               copyout(t, c, &ids[2], 4) ? -EFAULT : 0;
    }
    case LX_sched_yield:
        t->slice = 0;
        return 0;
    case LX_sched_getaffinity: {
        uint64_t mask = (1UL << ncpu) - 1;
        if (b < 8) return -EINVAL;
        return copyout(t, c, &mask, 8) ? -EFAULT : 8;
    }
    case LX_umask: {
        int old = p->umask;
        p->umask = a & 0777;
        return old;
    }
    case LX_prctl:
        /* Stage4 shares credentials across threads. This flag is irreversible
         * for the process and follows its descendants across fork and exec. */
        if (a == 38) { /* PR_SET_NO_NEW_PRIVS */
            if (b != 1 || c || r->r10 || r->r8) return -EINVAL;
            p->no_new_privs = true;
            return 0;
        }
        if (a == 39) { /* PR_GET_NO_NEW_PRIVS */
            if (b || c || r->r10 || r->r8) return -EINVAL;
            return p->no_new_privs;
        }
        return -EINVAL;
    case LX_arch_prctl:
        if (a == 0x1002 && b < USER_END) {
            t->fs_base = b;
            return 0;
        }
        if (a == 0x1003) return copyout(t, b, &t->fs_base, 8);
        return -EINVAL;
    case LX_set_robust_list:
        if (b != sizeof(struct robust_head)) return -EINVAL;
        t->robust = a;
        return 0;
    case LX_get_robust_list: {
        if (a && (int)a != t->tid) return -3;
        size_t size = sizeof(struct robust_head);
        if (copyout(t, b, &t->robust, 8)) return -EFAULT;
        return copyout(t, c, &size, 8);
    }
    case LX_futex:
        return futex(t);
    case LX_clone:
    case LX_fork:
    case LX_vfork:
    case LX_execve:
    case LX_wait4:
    case LX_set_tid_address:
    case LX_setpgid:
    case LX_getpgid:
    case LX_getpgrp:
    case LX_setsid:
    case LX_getsid:
        return linux_process(t);
    case LX_rt_sigaction:
    case LX_rt_sigprocmask:
    case LX_rt_sigreturn:
    case LX_rt_sigpending:
    case LX_kill:
    case LX_tkill:
    case LX_tgkill:
    case LX_rt_sigsuspend:
    case LX_pause:
    case LX_sigaltstack:
    case LX_alarm:
        return linux_signal(t);
    case LX_getrandom: {
        if (c & ~7UL) return -EINVAL;
        b = MIN(b, 65536UL);
        if (!user_range(p->mm, a, b, true)) return -EFAULT;
        random_bytes((void *)a, b);
        return b;
    }
    case LX_uname: {
        static const char name[6][65] = {"Linux",          "akaos", "6.1.0-akaos",
                                         "AkaOS", "x86_64",      "(none)"};
        return copyout(t, a, name, sizeof(name));
    }
    case LX_getrlimit:
        return limits(t, a, 0, b);
    case LX_setrlimit:
        return limits(t, a, b, 0);
    case LX_prlimit64:
        return a && (int)a != p->pid ? -3 : limits(t, b, c, r->r10);
    case LX_clock_gettime:
    case LX_clock_getres:
    case LX_gettimeofday:
    case LX_time: {
        bool tv = r->rax == LX_gettimeofday;
        uint64_t now = tv || r->rax == LX_time || a == 0 || a == 5 ? realtime_ticks() : ticks;
        if (r->rax == LX_time) {
            now /= HZ;
            if (a && copyout(t, a, &now, 8)) return -EFAULT;
            return now;
        }
        if (!tv && a > 7) return -EINVAL;
        if (!tv && (a == 2 || a == 3)) now = t->runtime;
        if (r->rax == LX_clock_getres) {
            if (!b) return 0;
            now = 1;
        }
        uint64_t ts[2] = {now / HZ, now % HZ * (tv ? 1000000UL / HZ : NS_PER_TICK)};
        return copyout(t, tv ? a : b, ts, sizeof(ts));
    }
    case LX_nanosleep:
    case LX_clock_nanosleep: {
        uint64_t delay;
        int err = timeout_ticks(t, r->rax == LX_nanosleep ? a : c, false, &delay);
        if (err) return err;
        uint64_t now = r->rax == LX_clock_nanosleep && (b & 1) ? (a ? ticks : realtime_ticks()) : 0;
        if (delay > now) {
            t->deadline = ticks + delay - now;
            t->state = SLEEPING;
        }
        return 0;
    }
    case LX_times: {
        uint64_t times[4] = {t->runtime};
        if (a && copyout(t, a, times, sizeof(times))) return -EFAULT;
        return ticks;
    }
    case LX_getrusage: {
        uint64_t usage[18] = {t->runtime / HZ, (t->runtime % HZ) * (1000000 / HZ)};
        return copyout(t, b, usage, sizeof(usage));
    }
    case LX_sysinfo: {
        uint64_t info[14] = {
            [0] = ticks / HZ, [4] = total_pages * PAGE, [5] = free_pages * PAGE, [13] = 1};
        return copyout(t, a, info, sizeof(info));
    }
    default:
        return linux_file(t);
    }
}

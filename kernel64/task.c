#include "kernel.h"
#include "linux64.h"
#include <initqueue.h>
#include <thread64.h>
#include <time.h>
#include <rtc.h>
#include <sys/wait.h>
#include <keyboard.h>
#include <usb.h>
#include <disk.h>
#include <net.h>
#include <e1000.h>
#include <fs_runtime.h>
#include <panic.h>

#define QUANTUM 3
struct task *tasks[MAX_TASKS];
static struct task *head, *tail;
static int next_tid = 1;
uint64_t ticks;

/* Only READY tasks are on the global FIFO. A running task belongs to exactly
 * one CPU. Blocked syscalls have no live C stack and can resume on any CPU. */
static void enqueue(struct task *t) {
    t->state = READY;
    t->next = NULL;
    t->channel = NULL;
    if (tail)
        tail->next = t;
    else
        head = t;
    tail = t;
}
void resume_task(struct task *t, long result) {
    t->regs.rax = result;
    enqueue(t);
}
static struct task *pick(struct cpu *c) {
    struct task *t = head;
    if (!t) return NULL;
    head = t->next;
    if (!head) tail = NULL;
    t->state = RUNNING;
    t->slice = QUANTUM;
    c->switches++;
    return t;
}
void block(struct task *t, enum state state, void *channel) {
    t->state = state;
    t->channel = channel;
    t->regs.rip -= 2; /* retry int 0x80 or SYSCALL after a wakeup, before any I/O */
}
void wake(enum state state, void *channel) {
    for (unsigned i = 0; i < MAX_TASKS; i++) {
        struct task *t = tasks[i];
        if (t && t->state == state && t->channel == channel) enqueue(t);
    }
}
void fp_reset(struct task *t) {
    memset(t->fp, 0, sizeof(t->fp));
    const uint16_t control = 0x37f;
    const uint32_t mxcsr = 0x1f80;
    memcpy(t->fp, &control, sizeof(control));
    memcpy(t->fp + 24, &mxcsr, sizeof(mxcsr));
}
static struct task *create(struct process *p) {
    for (unsigned i = 0; i < MAX_TASKS; i++)
        if (!tasks[i]) {
            struct task *t = kcalloc(1, sizeof(*t));
            if (!t) return NULL;
            t->tid = next_tid++;
            t->proc = p;
            if (!p->pid) p->pid = t->tid;
            p->threads++;
            tasks[i] = t;
            return t;
        }
    return NULL;
}
static const char *root_device(void) {
    switch (g_root_drive) {
    case DISK_BOOT_DRIVE: return "module";
    case DISK_USB: return "/dev/usb0";
    case DISK_NVME: return "/dev/nvme0n1";
    default: return g_root_drive ? "/dev/sdb" : "/dev/sda";
    }
}

void start_init(const char *path) {
    struct process *p = kcalloc(1, sizeof(*p));
    if (!p) panic64("init allocation");
    strcpy(p->cwd, "/root");
    p->umask = 022;
    p->pgid = p->sid = 1;
    file_init(p);
    struct task *t = create(p);
    int error = t ? load_image(t, path, 0, 0) : -ENOMEM;
    if (error) {
        print("init %s failed errno=%u\n", path, (uint64_t)-error);
        if (error == -ENOENT) print("init executable or ELF interpreter is missing from root disk\n");
        const char *why = "";
        switch (-error) {
        case ENOENT: why = " (ENOENT)  File not found"; break;
        case EACCES: why = " (EACCES)  Permission denied"; break;
        case ENOEXEC: why = " (ENOEXEC)  Cannot load ELF image"; break;
        case ENOMEM: why = " (ENOMEM)  Out of memory"; break;
        }
        char code[48];
        format(code, sizeof(code), "%u%s", (uint64_t)-error, why);
        panic_halt(&(struct panic_report){
            .reason = "cannot load init",
            .fields = {{"Init path", path}, {"Root", root_device()}, {"Errno", code}},
        });
    }
    print("init %s pid=1 rip=%x\n", path, t->regs.rip);
    enqueue(t);
}
static int fork_process(struct task *t, struct task **out) {
    struct process *src = t->proc;
    if (!src->linux_abi && (src->threads != 1 || src->pid != t->tid)) return -EBUSY;
    struct process *p = kcalloc(1, sizeof(*p));
    if (!p) return -ENOMEM;
    p->mm = vm_clone(src->mm);
    if (!p->mm) {
        kfree(p);
        return -ENOMEM;
    }
    struct task *child = create(p);
    if (!child) {
        vm_free(p->mm);
        kfree(p);
        return -EAGAIN;
    }
    strcpy(p->cwd, src->cwd);
    strcpy(p->name, src->name);
    p->parent = src->pid;
    p->init_owner = src->pid == 1 ? p->pid : src->init_owner;
    p->linux_abi = src->linux_abi;
    p->no_new_privs = src->no_new_privs;
    p->pgid = src->pgid;
    p->sid = src->sid;
    p->umask = src->umask;
    p->uid = src->uid;
    p->gid = src->gid;
    p->ruid = src->ruid;
    p->rgid = src->rgid;
    p->suid = src->suid;
    p->sgid = src->sgid;
    p->ngroups = src->ngroups;
    memcpy(p->groups, src->groups, sizeof(p->groups));
    p->login_session = src->login_session;
    memcpy(p->actions, src->actions, sizeof(p->actions));
    child->blocked = t->blocked;
    child->fs_base = t->fs_base;
    child->altstack = t->altstack;
    if (out) *out = child;
    file_inherit(p, src);
    child->regs = t->regs;
    child->regs.rax = 0;
    child->stack = t->stack;
    memcpy(child->fp, t->fp, sizeof(t->fp));
    enqueue(child);
    return p->pid;
}
static int spawn(struct task *t) {
    struct frame *r = &t->regs;
    struct mm *m = t->proc->mm;
    if (!executable(m, r->rbx) || !executable(m, r->rcx)) return -EFAULT;
    uintptr_t stack = vm_stack(m);
    if (!stack) return -ENOMEM;
    struct task *s = create(t->proc);
    if (!s) {
        vm_unstack(m, stack);
        return -EAGAIN;
    }
    s->stack = stack;
    s->regs = (struct frame){.rip = r->rbx,
                             .rdi = r->rcx,
                             .rsi = r->rdx,
                             .rsp = stack - 8,
                             .flags = 0x202,
                             .cs = 0x23,
                             .ss = 0x1b};
    fp_reset(s);
    enqueue(s);
    return s->tid;
}
static void reap(unsigned slot) {
    struct task *t = tasks[slot];
    if (t->tid == t->proc->pid) kfree(t->proc);
    kfree(t);
    tasks[slot] = NULL;
}
static void exit_group(struct task *, int, int);
static void finish(struct task *t, int status) {
    struct process *p = t->proc;
    if (p->pid == 1 && init_registered) panic64("PID 1 exited");
    robust_exit(t);
    if (t->clear_tid && !(t->clear_tid % 4) && user_range(p->mm, t->clear_tid, 4, true)) {
        __atomic_store_n((int *)t->clear_tid, 0, __ATOMIC_RELEASE);
        futex_wake(t, t->clear_tid, 1, ~0u);
    }
    t->state = ZOMBIE;
    t->status = status;
    if (p->pid == t->tid && !p->exiting) p->status = status;
    if (--p->threads) {
        if (!p->linux_abi && t->stack) vm_unstack(p->mm, t->stack);
        wake(WAIT_JOIN, p);
        return;
    }
    activate(kernel_root);
    vm_free(p->mm);
    p->mm = NULL;
    file_release(p);
    for (unsigned i = 0; i < MAX_TASKS; i++) {
        struct task *s = tasks[i];
        if (!s) continue;
        /* End background jobs before returning the console to login. */
        if (p->login_session == p->pid && s->proc != p && s->proc->login_session == p->pid)
            exit_group(s, 0, 9);
        if (s->proc == p && s->tid != p->pid)
            reap(i);
        else if (s->proc->parent == p->pid) {
            s->proc->parent = init_registered ? 1 : 0;
            if (init_registered) wake(WAIT_CHILD, (void *)1);
        }
    }
    wake(WAIT_CHILD, (void *)(uintptr_t)p->parent);
    if (p->parent) notify_process(p->parent, 17, p->pid);
}
static int wait_for(struct task *t, bool thread) {
    bool lx = t->regs.vector == LINUX_CALL;
    int id = lx ? t->regs.rdi : t->regs.rbx;
    uintptr_t status = lx ? t->regs.rsi : t->regs.rcx;
    bool found = false;
    for (unsigned i = 0; i < MAX_TASKS; i++) {
        struct task *s = tasks[i];
        if (!s || s == t) continue;
        struct process *p = s->proc;
        if (thread) {
            if (p != t->proc || s->tid == p->pid || s->tid != id) continue;
        } else if (p->parent != t->proc->pid || s->tid != p->pid || (id > 0 && id != s->tid) ||
                   (!id && p->pgid != t->proc->pgid) ||
                   (id < -1 && (unsigned)p->pgid != 0u - (unsigned)id))
            continue;
        found = true;
        if (s->state != ZOMBIE || (!thread && p->threads)) continue;
        if (status) {
            if (!user_range(t->proc->mm, status, sizeof(int), true)) return -EFAULT;
            int code = thread ? s->status : p->status;
            if (lx) code = p->exit_signal ? p->exit_signal : (code & 255) << 8;
            memcpy((void *)status, &code, sizeof(code));
        }
        int tid = s->tid;
        reap(i);
        return tid;
    }
    if (!found) return -ECHILD;
    if (thread)
        block(t, WAIT_JOIN, t->proc);
    else if (!(t->regs.rdx & WNOHANG))
        block(t, WAIT_CHILD, (void *)(uintptr_t)t->proc->pid);
    return 0;
}
/* A sibling executing on another CPU retires at its own next trap. Never
 * reclaim a live kernel stack, address space or FPU state remotely. */
static void exit_group(struct task *t, int status, int signal) {
    struct process *p = t->proc;
    if (p->exiting) return;
    p->exiting = true;
    p->status = status;
    p->exit_signal = signal;
    for (unsigned i = 0; i < MAX_TASKS; i++) {
        struct task *s = tasks[i];
        if (s && s->proc == p && s->state != ZOMBIE && s->state != RUNNING && s->state != READY)
            enqueue(s);
    }
}
static long clone_linux(struct task *t, unsigned flags, uintptr_t stack, uintptr_t ptid,
                        uintptr_t ctid, uintptr_t tls) {
    struct process *p = t->proc;
    struct task *child;
    if (stack >= USER_END) return -EINVAL;
    if ((flags & 0x100000) && !user_range(p->mm, ptid, 4, true)) return -EFAULT;
    if ((flags & 0x1200000) && (ctid % 4 || !user_range(p->mm, ctid, 4, true))) return -EFAULT;
    if ((flags & 0x80000) && tls >= USER_END) return -EINVAL;
    if (flags & 0x10000) { /* CLONE_THREAD, shared VM, signal actions and file table */
        if ((flags & 0xf00) != 0xf00 || !stack || !user_range(p->mm, stack - 8, 8, true))
            return -EINVAL;
        child = create(p);
        if (!child) return -EAGAIN;
        child->regs = t->regs;
        child->regs.rax = 0;
        child->blocked = t->blocked;
        child->fs_base = t->fs_base;
        memcpy(child->fp, t->fp, sizeof(t->fp));
        enqueue(child);
    } else {
        if ((flags & 0x100) && !(flags & 0x4000)) return -EINVAL;
        int result = fork_process(t, &child);
        if (result < 0) return result;
    }
    if (stack) child->regs.rsp = stack;
    if (flags & 0x80000) child->fs_base = tls;
    /* A process clone has write-protected the parent's pages for COW. */
    if ((flags & 0x100000) && user_range(p->mm, ptid, 4, true)) *(int *)ptid = child->tid;
    if (flags & 0x200000) child->clear_tid = ctid;
    if (flags & 0x1000000) child->set_tid = ctid;
    return child->tid;
}
long linux_process(struct task *t) {
    struct frame *r = &t->regs;
    struct process *p = t->proc;
    switch (r->rax) {
    case LX_clone:
        return clone_linux(t, r->rdi, r->rsi, r->rdx, r->r10, r->r8);
    case LX_fork:
    case LX_vfork:
        return fork_process(t, NULL);
    case LX_execve: {
        char path[PATH_LEN];
        if (!path_from(p, r->rdi, path)) return -ENOENT;
        return load_image(t, path, r->rsi, r->rdx);
    }
    case LX_wait4:
        if (r->r10) {
            if (!user_range(p->mm, r->r10, 144, true)) return -EFAULT;
            memset((void *)r->r10, 0, 144);
        }
        return wait_for(t, false);
    case LX_set_tid_address:
        t->clear_tid = r->rdi;
        return t->tid;
    case LX_setsid:
        p->sid = p->pgid = p->pid;
        return p->pid;
    case LX_getpgrp:
        return p->pgid;
    case LX_setpgid:
    case LX_getpgid:
    case LX_getsid:
        for (unsigned i = 0; i < MAX_TASKS; i++) {
            struct task *s = tasks[i];
            if (!s || s->proc->pid != (r->rdi ? (int)r->rdi : p->pid)) continue;
            if (r->rax == LX_getpgid) return s->proc->pgid;
            if (r->rax == LX_getsid) return s->proc->sid;
            if (s->proc != p && s->proc->parent != p->pid) return -1;
            if ((int)r->rsi < 0) return -EINVAL;
            s->proc->pgid = r->rsi ? (int)r->rsi : s->proc->pid;
            return 0;
        }
        return -3;
    default:
        return -ENOSYS;
    }
}
static uint64_t preemptions(void) {
    uint64_t n = 0;
    for (unsigned i = 0; i < ncpu; i++)
        n += cpus[i].preemptions;
    return n;
}
static long call(struct task *t, struct cpu *cpu) {
    const struct frame *r = &t->regs;
    struct process *p = t->proc;
    switch ((unsigned)r->rax) {
    case SYS_INITCTL: {
        if (r->rbx == INIT_POST) {
            if (p->uid) return -EACCES;
            struct init_request request;
            if (!user_range(p->mm, r->rcx, sizeof request, false)) return -EFAULT;
            memcpy(&request, (void *)r->rcx, sizeof request);
            return init_post(&request);
        }
        if (p->pid != 1) return -EACCES;
        if (r->rbx == INIT_REGISTER) { init_registered = 1; return 0; }
        if (r->rbx == INIT_WAIT) {
            if (r->rcx) {
                if (!user_range(p->mm, r->rcx, sizeof(struct init_request), true)) return -EFAULT;
                if (init_take((void *)r->rcx)) return 1;
            }
            t->deadline = ticks + HZ / 10;
            t->state = SLEEPING;
            return 0;
        }
        if (r->rbx == INIT_TREE || r->rbx == INIT_BROADCAST) {
            if (r->rdx != 9 && r->rdx != 15) return -EINVAL;
            for (unsigned i = 0; i < MAX_TASKS; i++) {
                struct task *s = tasks[i];
                if (!s || s->proc->pid == 1 || s->state == ZOMBIE) continue;
                if (r->rbx == INIT_TREE && s->proc->init_owner != (int)r->rcx) continue;
                if (r->rdx == 9 || !s->proc->linux_abi) exit_group(s, 128+r->rdx, r->rdx);
                else send_signal(s, r->rdx, 1);
            }
            return 0;
        }
        return -EINVAL;
    }
    case SYS_GETPID:
        return p->pid;
    case SYS_GETPPID:
        return p->parent;
    case SYS_GETTID:
        return t->tid;
    case SYS_GETCPU:
        return cpu - cpus;
    case SYS_SCHED_INFO: {
        if (!user_range(p->mm, r->rbx, sizeof(struct sched_info), true)) return -EFAULT;
        struct sched_info info = {ncpu,          ticks,      preemptions(), free_pages,
                                  demand_faults, cow_faults, cow_copies};
        memcpy((void *)r->rbx, &info, sizeof(info));
        return 0;
    }
    case SYS_YIELD:
        t->slice = 0;
        return 0;
    case SYS_FORK:
        return fork_process(t, NULL);
    case SYS_WAITPID:
        return wait_for(t, false);
    case SYS_THREAD_CREATE:
        return spawn(t);
    case SYS_THREAD_JOIN:
        return wait_for(t, true);
    case SYS_EXECVE: {
        char path[PATH_LEN];
        if (!path_from(p, r->rbx, path)) return -EFAULT;
        int result = load_image(t, path, r->rcx, r->rdx);
        if (!result) {
            /* No other live threads can cross exec. Discard unjoined exit records. */
            for (unsigned i = 0; i < MAX_TASKS; i++)
                if (tasks[i] && tasks[i] != t && tasks[i]->proc == p) reap(i);
        }
        return result;
    }
    case SYS_BRK:
    case SYS_MMAP:
    case SYS_MUNMAP:
        return vm_call(t);
    case SYS_CLOCK_GETTIME: {
        if (!user_range(p->mm, r->rcx, sizeof(struct timespec), true)) return -EFAULT;
        struct timespec ts = {ticks / HZ, (ticks % HZ) * (1000000000 / HZ)};
        if (!r->rbx) {
            ts.tv_sec = rtc_get_epoch();
            ts.tv_nsec = 0;
        }
        memcpy((void *)r->rcx, &ts, sizeof(ts));
        return 0;
    }
    case SYS_NANOSLEEP: {
        struct timespec ts;
        if (!user_range(p->mm, r->rbx, sizeof(ts), false)) return -EFAULT;
        memcpy(&ts, (void *)r->rbx, sizeof(ts));
        if (ts.tv_nsec >= 1000000000) return -EINVAL;
        t->deadline = ticks + (uint64_t)ts.tv_sec * HZ +
                      (ts.tv_nsec + (1000000000 / HZ) - 1) / (1000000000 / HZ);
        if (t->deadline > ticks) t->state = SLEEPING;
        return 0;
    }
    case SYS_GPU_SCALE:
        return gpu_scale(t);
    case SYS_KILL:
        if ((int)r->rcx != 9) return -EINVAL;
        for (unsigned i=0;i<MAX_TASKS;i++) {
            struct task *s=tasks[i];
            if (!s || s->proc->pid!=(int)r->rbx) continue;
            if (s->proc->pid==1 || !may_signal(p,s->proc,9)) return -EACCES;
            exit_group(s,0,9);
            return 0;
        }
        return -3;
    case SYS_POWER:
        if (p->uid || (init_registered && p->pid != 1)) return -EACCES;
        if (!flush_mappings(0, false) || !buffer_sync()) return -EIO;
        if (r->rbx == POWER_REBOOT) {
            outb(0xcf9, 2); outb(0xcf9, 6);
            keyboard_request_reset();
        }
        if (r->rbx == POWER_OFF) {
            outw(0x604, 0x2000);
            outw(0xb004, 0x2000);
        }
        return -ENODEV;
    default:
        return file_call(t);
    }
}
static void timer_tick(void) {
    ticks++;
    poll_input();
    for (unsigned i = 0; i < MAX_TASKS; i++) {
        struct task *t = tasks[i];
        if (!t) continue;
        if (t->proc->alarm && t->proc->alarm <= ticks) {
            t->proc->alarm = 0;
            notify_process(t->proc->pid, 14, 0);
        }
        if (t->state == SLEEPING && t->deadline <= ticks) enqueue(t);
        if (t->state == WAIT_EVENT) enqueue(t);
        if (t->state == WAIT_FUTEX && t->deadline && t->deadline <= ticks)
            resume_task(t, -ETIMEDOUT);
        if (t->state == ZOMBIE && t->proc->linux_abi && t->tid != t->proc->pid) {
            reap(i);
            continue;
        }
        if (t->state == ZOMBIE && !t->proc->threads && !t->proc->parent) reap(i);
    }
}

/* A gate either returns to user mode with a complete saved frame, or to the
 * per-CPU idle loop. No scheduling while running on another CPU's C stack. */
int dispatch(struct frame *f, uintptr_t cr2) {
    if (!(f->cs & 3) && f->vector < 32) {
        print("kernel exception %u rip=%x err=%x cr2=%x\n", f->vector, f->rip, f->error, cr2);
        panic_exception(f->vector, f->rip, f->error, cr2);
    }
    struct cpu *c = this_cpu();
    kernel_lock(c);
    struct task *t = c->current;
    if (t) {
        t->regs = *f;
        __asm__ volatile("fxsave64 %0" : "=m"(t->fp));
    }
    if (f->vector == TIMER) {
        eoi();
        c->interrupts++;
        if (c == cpus) timer_tick();
        if (t) {
            t->runtime++;
            if (!--t->slice && head) c->preemptions++;
        }
    } else if (f->vector == USER_MSI) {
        user_pci_interrupt();
        eoi();
    } else if (f->vector == FLUSH)
        eoi();
    else if (t && ((f->vector == CALL && t->proc->linux_abi) ||
                   (f->vector == LINUX_CALL && !t->proc->linux_abi))) {
        t->regs.rax = -ENOSYS;
    } else if (t && f->vector == CALL && (unsigned)f->rax != SYS_EXIT) {
        long result = call(t, c);
        if (t->state == RUNNING || t->state == SLEEPING) t->regs.rax = result;
    } else if (t && f->vector == LINUX_CALL) {
        if (f->rax == LX_exit || f->rax == LX_exit_group) {
            if (f->rax == LX_exit_group) exit_group(t, f->rdi & 255, 0);
            finish(t, f->rdi & 255);
            t = c->current = NULL;
        } else {
            long result = linux_call(t);
            if (t->state == RUNNING || t->state == SLEEPING) t->regs.rax = result;
        }
    } else if (t && f->vector != 255) {
        if (f->vector != 14 || !fault(t->proc->mm, cr2, f->error)) {
            int status = f->rbx;
            if (f->vector != CALL && t->proc->linux_abi) {
                int sig = f->vector == 0 ? 8 : f->vector == 6 ? 4 : f->vector == 3 ? 5 : 11;
                t->fault_signal = sig;
                t->fault_address = f->vector == 14 ? cr2 : f->rip;
                send_signal(t, sig, 0);
            } else {
                if (f->vector != CALL) {
                    print("user exception=%u tid=%u rip=%x error=%x addr=%x\n", f->vector,
                          (uint64_t)t->tid, f->rip, f->error, cr2);
                    status = 128 + (f->vector == 14 ? 11 : 6);
                }
                finish(t, status);
                t = c->current = NULL;
            }
        }
    }
    if (t && t->proc->exiting && t->state != RUNNING) {
        finish(t, t->proc->status);
        t = c->current = NULL;
    }
    if (t && t->state != RUNNING) t = NULL;
    if (t && !t->slice) {
        enqueue(t);
        t = NULL;
    }
    for (;;) {
        if (!t) t = pick(c);
        if (!t) {
            activate(kernel_root);
            c->current = NULL;
            break;
        }
        if (c->current != t) activate(vm_root(t->proc->mm));
        c->current = t;
        if (t->set_tid) {
            if (user_range(t->proc->mm, t->set_tid, 4, true)) *(int *)t->set_tid = t->tid;
            t->set_tid = 0;
        }
        int sig = t->proc->exiting ? 0 : deliver_signal(t);
        if (sig) exit_group(t, 128 + sig, sig);
        if (t->proc->exiting) {
            finish(t, t->proc->status);
            t = c->current = NULL;
            continue;
        }
        if (t->state != RUNNING) {
            t = NULL;
            continue;
        }
        *f = t->regs;
        set_tls(t->fs_base);
        __asm__ volatile("fxrstor64 %0" ::"m"(t->fp));
        break;
    }
    kernel_unlock();
    return t != NULL;
}

unsigned proc_report(char *buf, size_t cap, const char *name) {
    size_t n = 0;
#define APPEND(...) (n += format(buf + n, cap - n, __VA_ARGS__))
    if (!strcmp(name, "version"))
        APPEND("AkaOS 0.1 x86_64\n");
    else if (!strcmp(name, "cmdline"))
        APPEND("%s\n", boot_cmdline);
    else if (!strcmp(name, "mounts"))
        APPEND("%s / ext2 rw 0 0\nproc /proc proc ro 0 0\n", root_device());
    else if (!strcmp(name, "net")) {
        APPEND("Driver: %s\nLink: %s\n", nic_name, net.link ? "up" : "down");
        const uint32_t addresses[] = {net.ip, net.mask, net.gateway, net.dns};
        const char *labels[] = {"Address", "Mask", "Gateway", "DNS"};
        for (unsigned i = 0; i < COUNT(addresses); i++) {
            uint64_t v = addresses[i];
            APPEND("%s: %u.%u.%u.%u\n", labels[i], v>>24, (v>>16)&255, (v>>8)&255, v&255);
        }
        APPEND("RX: %u TX: %u\n", (uint64_t)net.rx, (uint64_t)net.tx);
    }
    else if (!strcmp(name, "input")) {
        struct keyboard_status k;
        struct usb_input_status u;
        keyboard_get_status(&k);
        usb_input_status(&u);
        APPEND("USBKeyboards: %u\nUSBMice: %u\nPS2Initialized: %u\nUSBScancodes: %u\nPS2Scancodes: "
               "%u\n",
               (uint64_t)u.keyboards, (uint64_t)u.mice, (uint64_t)k.ps2_initialized,
               (uint64_t)k.usb_scancodes, (uint64_t)k.ps2_scancodes);
    } else if (!strcmp(name, "meminfo")) {
        APPEND("MemTotal: %u kB\nMemFree: %u kB\nKernelHeap: %u kB\n", total_pages * 4,
               free_pages * 4, heap_pages * 4);
        APPEND("Scope: EFI conventional memory after reservations\n");
    } else if (!strcmp(name, "uptime"))
        APPEND("%u.%u%u\n", ticks / HZ, (ticks / 10) % 10, ticks % 10);
    else if (!strcmp(name, "vmstat")) {
        APPEND("demand %u\ncow %u\ncopies %u\npreemptions %u\n", demand_faults, cow_faults,
               cow_copies, preemptions());
    } else if (!strcmp(name, "cpuinfo")) {
        for (unsigned i = 0; i < ncpu; i++) {
            struct cpu *c = &cpus[i];
            APPEND("cpu %u apic %u ticks %u switches %u preemptions %u\n", (uint64_t)i,
                   (uint64_t)c->apic, c->interrupts, c->switches, c->preemptions);
        }
    } else if (!strcmp(name, "tasks")) {
        static const char *states[] = {"ready", "running", "sleep", "wait",  "join",   "input",
                                       "pipe",  "zombie",  "futex", "event", "signal", "stopped"};
        APPEND("PID TID PPID STATE TICKS NAME\n");
        for (unsigned i = 0; i < MAX_TASKS; i++)
            if (tasks[i]) {
                struct task *t = tasks[i];
                APPEND("%u %u %u %s %u %s\n", (uint64_t)t->proc->pid, (uint64_t)t->tid,
                       (uint64_t)t->proc->parent, states[t->state], t->runtime, t->proc->name);
            }
    }
#undef APPEND
    return n;
}

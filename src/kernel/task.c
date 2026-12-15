#include "task.h"
#include <initctl.h>
#include <panic.h>
extern int native_init_active;
#include "elf.h"
#include "gdt.h"
#include "memory.h"
#include "debug.h"
#include "fd.h"
#include "string.h"
#include "vfs.h"

task_t tasks[MAX_TASKS];
task_t *current_task = NULL;
static uint32_t next_pid = 1;

extern struct tss_entry tss;

static bool have_fxsave;

void task_fp_init(void) {
    unsigned a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1));
    if ((d & (3u << 24)) != (3u << 24)) return;
    __asm__ volatile("mov %%cr0,%0" : "=r"(a));
    a = (a & ~12u) | 2u;
    __asm__ volatile("mov %0,%%cr0" :: "r"(a));
    __asm__ volatile("mov %%cr4,%0" : "=r"(a));
    __asm__ volatile("mov %0,%%cr4" :: "r"(a | 0x600u));
    have_fxsave = true;
}

void task_set_image(task_t *t, const struct elf_image *image) {
    t->linux32.active = image && image->linux_abi;
    t->linux32.brk_min = t->linux32.brk = t->linux32.active ? image->brk : 0;
    t->linux32.tls = 0;
    memset(t->fp_state, 0, sizeof(t->fp_state));
    t->fp_state[0] = 0x7f; t->fp_state[1] = 3;    /* x87 control word */
    t->fp_state[24] = 0x80; t->fp_state[25] = 0x1f; /* MXCSR */
    if (current_task == t) {
        gdt_set_tls(0);
        if (have_fxsave) __asm__ volatile("fxrstor %0" :: "m"(t->fp_state));
    }
}

static void task_init_common(task_t *t, uint32_t entry, uint32_t *pd, uint32_t ustk)
{
    t->state = TASK_READY;
    t->exit_status = 0;
    t->page_directory = pd;
    t->entry_point = entry;
    t->user_stack_top = ustk;
    t->waiting_for_pid = 0;
    t->waiting_is_waitpid = false;
    memset(t->signal_handlers, 0, sizeof(t->signal_handlers));
    t->signal_pending = 0;
    t->signal_delivering = false;
    strcpy(t->name, "[task]");
}

/* Build a fake interrupt frame on the kernel stack so that
   when the scheduler context-switches to this task for the first time,
   popping registers + iret will jump to user mode. */
static void setup_kernel_stack(task_t *t, uint32_t entry, uint32_t user_stack_top)
{
    uint32_t *sp = (uint32_t *)(t->kernel_stack_top - sizeof(struct syscall_regs));
    struct syscall_regs *f = (struct syscall_regs *)sp;

    f->gs = 0x23;
    f->fs = 0x23;
    f->es = 0x23;
    f->ds = 0x23;
    f->edi = 0;
    f->esi = 0;
    f->ebp = 0;
    f->esp_dummy = 0;
    f->ebx = 0;
    f->edx = 0;
    f->ecx = 0;
    f->eax = 0;
    f->eip = entry;
    f->cs = 0x1B;
    f->eflags = 0x202;
    f->user_esp = user_stack_top;
    f->user_ss = 0x23;

    t->kernel_esp = (uint32_t)sp;
}

/* Allocate physical pages for the user stack and map them into
   the task's private address space at the fixed user stack window. */
uint32_t alloc_user_stack(uint32_t *page_directory, uint32_t stack_top)
{
    uint32_t stack_base = stack_top - USER_STACK_SIZE;

    for (uint32_t vaddr = stack_base; vaddr < stack_top; vaddr += 0x1000) {
        uint32_t phys = pmm_alloc_frame();
        if (phys == 0) {
            dbg_msg("task", "user stack alloc failed");
            return 0;
        }

        if (!paging_map_user_page(page_directory, vaddr, phys)) {
            pmm_free_frame(phys);
            dbg_msg("task", "user stack map failed");
            return 0;
        }

        memset((void *)phys, 0, 0x1000);
    }
    return stack_top;
}

static int create_task(uint32_t entry_point, uint32_t *page_directory, uint32_t user_stack_top,
                       const struct elf_image *image, const char *path)
{
    task_t *t = NULL;
    for (int i = 0; i < MAX_TASKS; i++) {
        if (tasks[i].state == TASK_UNUSED) {
            t = &tasks[i];
            break;
        }
    }
    if (!t) {
        dbg_msg("task", "no free task slot");
        return -1;
    }

    uint8_t *kstack = (uint8_t *)kmalloc(KERNEL_STACK_SIZE);
    if (!kstack) {
        dbg_msg("task", "kernel stack alloc failed");
        return -1;
    }

    if (page_directory == 0) {
        dbg_msg("task", "missing page directory");
        kfree(kstack);
        return -1;
    }

    char *argv[] = {(char *)path, NULL};
    uint32_t ustk = 0;
    if (image) {
        /* Keep the historical empty argument list for native init. */
        char **args = image->linux_abi ? argv : NULL;
        if (elf_build_stack(page_directory, image, path, args, NULL, false, &ustk) < 0)
            ustk = 0;
    } else {
        /* Empty argc/argv/envp frame for the native startup code. */
        ustk = alloc_user_stack(page_directory, user_stack_top);
        if (ustk) ustk -= 16;
    }
    if (ustk == 0) {
        kfree(kstack);
        return -1;
    }

    file_t **fds = fd_table_create_default();
    if (!fds) {
        kfree(kstack);
        return -1;
    }
    t->pid = next_pid++;
    t->parent_pid = current_task ? (int)current_task->pid : 0;
    t->init_owner = current_task ? (current_task->pid == 1 ? t->pid : current_task->init_owner) : 0;
    task_init_common(t, entry_point, page_directory, ustk);
    task_set_image(t, image);
    t->kernel_stack_top = (uint32_t)kstack + KERNEL_STACK_SIZE;

    t->fd_table = fds;

    /* New tasks start in the filesystem root. */
    t->cwd_node = g_root_node;
    strcpy(t->cwd_path, "/");

    setup_kernel_stack(t, entry_point, ustk);

    dbg_kv("task", "created pid", t->pid);
    return 0;
}

int task_create_elf(const struct elf_image *image, uint32_t *pd, const char *path) {
    return create_task(image->entry, pd, USER_STACK_TOP, image, path);
}

int task_create(uint32_t entry, uint32_t *pd, uint32_t top) {
    return create_task(entry, pd, top, NULL, NULL);
}

uint32_t task_last_created_pid(void)
{
    return (next_pid > 1) ? (next_pid - 1) : 0;
}

void task_set_name(uint32_t pid, const char *path)
{
    if (!path) return;
    const char *name = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' && p[1]) name = p + 1;
    for (int i = 0; i < MAX_TASKS; i++) {
        if (tasks[i].state == TASK_UNUSED || tasks[i].pid != pid) continue;
        strncpy(tasks[i].name, name, sizeof(tasks[i].name) - 1);
        tasks[i].name[sizeof(tasks[i].name) - 1] = '\0';
        return;
    }
}

/* Wake a task that is blocked (TASK_WAITING) on this exiting task.
   For waitpid waiters, writes the child pid + exit status into the
   waiter's saved syscall frame; for sys_exec waiters, writes the
   exit status (existing behaviour). */
/* Wake any task blocked on this (now-exiting) task, and deliver the
   waitpid/sys_exec result into the waiter's saved syscall frame. */
static void wake_waiter_of(task_t *child)
{
    if (!child->parent_pid) child->collected = true;
    for (int i = 0; i < MAX_TASKS; i++) {
        if (tasks[i].state != TASK_UNUSED && tasks[i].parent_pid == child->pid) {
            tasks[i].parent_pid = native_init_active ? 1 : 0;
            if (!native_init_active) tasks[i].collected = true;
        }
        if (tasks[i].state == TASK_WAITING &&
            tasks[i].pid == child->parent_pid &&
            (tasks[i].waiting_for_pid == 0 ||
             tasks[i].waiting_for_pid == child->pid)) {
            tasks[i].state = TASK_READY;

            struct syscall_regs *r = (struct syscall_regs *)tasks[i].kernel_esp;
            if (r) {
                if (tasks[i].waiting_is_waitpid) {
                    r->eax = child->pid;
                    int *st = (int *)r->ecx;
                    if (st) {
                        paging_switch_directory(tasks[i].page_directory);
                        *st = task_wait_status(&tasks[i], child);
                        paging_switch_directory(current_task->page_directory);
                    }
                } else {
                    r->eax = child->exit_status;
                }
            }

            tasks[i].waiting_for_pid = 0;
            tasks[i].waiting_is_waitpid = false;
            child->collected = true;
        }
    }
}

void task_exit(uint32_t status)
{
    if (current_task) {
        if (current_task->pid == 1 && native_init_active) panic("PID 1 exited");
        current_task->exit_status = status;
        /* Close the task's file descriptors now (Linux 0.01 closes files on
           exit): this marks pipe ends closed and wakes blocked readers so
           they see EOF / EPIPE even if the task is never reaped. */
        if (current_task->fd_table) {
            fd_table_free(current_task->fd_table);
            current_task->fd_table = NULL;
        }
        current_task->state = TASK_ZOMBIE;
        dbg_kv("task", "exit pid", current_task->pid);
        wake_waiter_of(current_task);
    }
}

/* The caller resumes another task's saved syscall frame, or falls back
 * to the kernel shell if there is no runnable task. */
uint32_t task_fault(uint32_t signal) {
    if (!current_task) return 0;
    dbg_kv("task", "fatal signal", signal);
    current_task->exit_signal = signal;
    task_exit(128 + signal);
    return do_schedule();
}

/* Force-terminate a task (used by do_kill default actions). */
void task_terminate(uint32_t pid, uint32_t status)
{
    for (int i = 0; i < MAX_TASKS; i++) {
        if (tasks[i].pid == pid && tasks[i].state != TASK_UNUSED) {
            task_t *t = &tasks[i];
            t->exit_status = status;
            if (t->fd_table) {
                fd_table_free(t->fd_table);
                t->fd_table = NULL;
            }
            t->state = TASK_ZOMBIE;
            dbg_kv("task", "terminate pid", pid);
            wake_waiter_of(t);
            return;
        }
    }
}

/* ---------------------------------------------------------------
 * Linux 0.01-style wait queues.
 *
 * A blocked task's saved frame is replaced by `block_frame`, an iret
 * frame that re-enters the kernel at kernel_block_trampoline. The
 * trampoline restores cont_esp and jumps to cont_ip, a self-contained
 * continuation function that re-derives its state from the (untouched)
 * user syscall frame. When finished it returns the user frame pointer,
 * which boot.s uses to pop the frame and iret back to user mode.
 * --------------------------------------------------------------- */

void wake_up(task_t **p)
{
    task_t *t;
    if (!p) return;
    while ((t = *p) != NULL) {
        *p = t->wait_next;
        t->wait_next = NULL;
        if (t->state == TASK_UNINTERRUPTIBLE) {
            t->state = TASK_READY;
        }
    }
}

uint32_t sleep_on(task_t **p, uint32_t cont_ip)
{
    task_t *t = current_task;
    task_t *tmp;
    if (!p || !t) return 0;

    tmp = *p;
    *p = t;
    t->wait_next = tmp;

    t->cont_ip  = cont_ip;
    t->cont_esp = (uint32_t)(t->kernel_stack_top -
                             sizeof(struct syscall_regs) - 256);

    {
        struct syscall_regs *bf = &t->block_frame;
        memset(bf, 0, sizeof(*bf));
        bf->gs = bf->fs = bf->es = bf->ds = 0x10;
        bf->eip    = (uint32_t)kernel_block_trampoline;
        bf->cs     = 0x08;
        bf->eflags = 0x2;              /* IF off, like normal kernel code */
        bf->user_esp = t->cont_esp;    /* smuggled: trampoline reads these */
        bf->user_ss  = t->cont_ip;
        t->kernel_esp = (uint32_t)bf;
    }

    t->state  = TASK_UNINTERRUPTIBLE;
    t->blocked = true;

    uint32_t sched = do_schedule();
    if (sched) {
        /* Switched away. When re-woken, control resumes at cont_ip via the
           trampoline, not here. */
        return sched;
    }

    /* No runnable task: abort the block and stay in this syscall. */
    t->state  = TASK_READY;
    t->blocked = false;
    *p = tmp;
    return 0;
}

/* Copy the parent's live syscall frame into a fresh kernel stack so that
   the fork child resumes in user mode right after the int 0x80 that called
   fork(), with eax == 0. */
static int fork_child_frame(task_t *child, struct syscall_regs *parent_frame)
{
    uint8_t *kstack = (uint8_t *)kmalloc(KERNEL_STACK_SIZE);
    if (!kstack) {
        dbg_msg("task", "fork kstack alloc failed");
        return -1;
    }

    struct syscall_regs *frame =
        (struct syscall_regs *)(kstack + KERNEL_STACK_SIZE - sizeof(struct syscall_regs));
    memcpy(frame, parent_frame, sizeof(struct syscall_regs));
    frame->eax = 0;

    child->kernel_stack_top = (uint32_t)kstack + KERNEL_STACK_SIZE;
    child->kernel_esp = (uint32_t)frame;
    return 0;
}

int do_fork(struct syscall_regs *regs)
{
    if (!current_task || !regs) {
        return -1;
    }

    task_t *t = NULL;
    for (int i = 0; i < MAX_TASKS; i++) {
        if (tasks[i].state == TASK_UNUSED) {
            t = &tasks[i];
            break;
        }
    }
    if (!t) {
        dbg_msg("task", "no free task slot");
        return -1;
    }

    uint32_t *new_pd = paging_clone_user_directory(current_task->page_directory);
    if (new_pd == 0) {
        dbg_msg("task", "fork address space clone failed");
        return -1;
    }

    file_t **child_fd = fd_table_dup(current_task->fd_table);
    if (!child_fd) {
        paging_destroy_user_directory(new_pd);
        return -1;
    }

    memset(t, 0, sizeof(task_t));
    t->pid = next_pid++;
    t->parent_pid = current_task->pid;
    t->init_owner = current_task->pid == 1 ? t->pid : current_task->init_owner;
    task_init_common(t, current_task->entry_point, new_pd, current_task->user_stack_top);
    t->linux32 = current_task->linux32;
    /* glibc fork uses clone(SIGCHLD | CHILD_SETTID | CHILD_CLEARTID).
     * Only the child's private copy of the thread ID may change. */
    if (t->linux32.active && regs->eax == 120 && (regs->ebx & 0x01000000u)) {
        const uint8_t *pid = (const uint8_t *)&t->pid;
        for (unsigned i = 0; i < sizeof(t->pid); i++)
            *(uint8_t *)page_get_phys(new_pd, regs->edi + i) = pid[i];
    }
    if (have_fxsave) __asm__ volatile("fxsave %0" : "=m"(t->fp_state));
    memcpy(t->name, current_task->name, sizeof(t->name));
    t->fd_table = child_fd;
    memcpy(t->close_on_exec, current_task->close_on_exec, sizeof(t->close_on_exec));
    t->cwd_node = current_task->cwd_node;
    strcpy(t->cwd_path, current_task->cwd_path);
    memcpy(t->signal_handlers, current_task->signal_handlers,
           sizeof(t->signal_handlers));

    if (fork_child_frame(t, regs) != 0) {
        fd_table_free(child_fd);
        paging_destroy_user_directory(new_pd);
        memset(t, 0, sizeof(task_t));
        return -1;
    }

    /* Parent sees the child's pid as fork()'s return value. */
    regs->eax = t->pid;
    return (int)t->pid;
}

static task_t *pick_next(void)
{
    int start = 0;
    if (current_task) {
        int idx = current_task - tasks;
        start = (idx + 1) % MAX_TASKS;
    }

    for (int i = 0; i < MAX_TASKS; i++) {
        int idx = (start + i) % MAX_TASKS;
        if (tasks[idx].state == TASK_READY) {
            return &tasks[idx];
        }
    }
    return NULL;
}

/* The trampoline lives at USER_TRAMPOLINE_ADDR in every user address space:
     mov eax, SYS_SIGRETURN ; int 0x80
   A signal handler returns to it, which re-enters the kernel and restores
   the interrupted user frame. */
static const uint8_t g_signal_trampoline[8] = {
    0xB8, 0x2C, 0x00, 0x00, 0x00,  /* mov eax, 44 (SYS_SIGRETURN) */
    0xCD, 0x80,                    /* int 0x80 */
};

static void deliver_one_signal(task_t *t)
{
    if (t->blocked || t->signal_pending == 0 || t->signal_delivering) {
        return;
    }

    struct syscall_regs *f = (struct syscall_regs *)t->kernel_esp;
    /* A PIT tick can interrupt a tty or socket wait in ring 0. Only a
     * ring-3 frame contains the user ESP and SS needed for delivery. */
    if (!f || (f->cs & 3) != 3) {
        return;
    }

    for (int sig = 1; sig < 32; sig++) {
        uint32_t bit = 1u << sig;
        if (!(t->signal_pending & bit)) {
            continue;
        }

        uint32_t handler = t->signal_handlers[sig];
        if (handler == SIG_IGN) {
            t->signal_pending &= ~bit;
            continue;
        }
        if (handler == SIG_DFL) {
            /* Default action already applied at kill() time. */
            t->signal_pending &= ~bit;
            continue;
        }

        /* User handler: redirect the resume frame to the handler and push
           the trampoline return address on the user stack. */
        uint32_t tramp_page = USER_TRAMPOLINE_ADDR & 0xFFFFF000u;
        uint32_t tramp_phys = page_get_phys(t->page_directory, tramp_page);
        if (tramp_phys == 0) {
            tramp_phys = pmm_alloc_frame();
            if (tramp_phys == 0 ||
                !paging_map_user_page(t->page_directory, tramp_page, tramp_phys)) {
                t->signal_pending &= ~bit;
                continue;
            }
        }
        memcpy((void *)(tramp_phys + (USER_TRAMPOLINE_ADDR & 0xFFF)),
               g_signal_trampoline, sizeof(g_signal_trampoline));

        uint32_t *user_sp = (uint32_t *)page_get_phys(t->page_directory, f->user_esp - 4);
        if (user_sp == 0) {
            t->signal_pending &= ~bit;
            continue;
        }

        t->signal_saved = *f;
        t->signal_delivering = true;
        t->signal_pending &= ~bit;

        *user_sp = USER_TRAMPOLINE_ADDR;
        f->user_esp -= 4;
        f->eip = handler;
        f->eax = (uint32_t)sig;
        return;
    }
}

void task_reap(task_t *child)
{
    if (child->kernel_stack_top)
        kfree((void *)(child->kernel_stack_top - KERNEL_STACK_SIZE));
    paging_destroy_user_directory(child->page_directory);
    if (child->fd_table) fd_table_free(child->fd_table);
    memset(child, 0, sizeof(*child));
}

void task_reap_collected(void)
{
    for (int i = 0; i < MAX_TASKS; i++) {
        if (tasks[i].state == TASK_ZOMBIE && tasks[i].collected && &tasks[i] != current_task)
            task_reap(&tasks[i]);
    }
}

uint32_t do_schedule(void)
{
    if (current_task && current_task->state == TASK_RUNNING) {
        current_task->state = TASK_READY;
    }

    task_t *next = pick_next();
    if (!next && native_init_active) {
        if (have_fxsave && current_task)
            __asm__ volatile("fxsave %0" : "=m"(current_task->fp_state));
        current_task = NULL;
        paging_switch_directory(kernel_pd);
        do {
            __asm__ volatile("sti; hlt; cli" ::: "memory");
            next = pick_next();
        } while (!next);
    }
    if (next) {
        if (have_fxsave && next != current_task) {
            if (current_task) __asm__ volatile("fxsave %0" : "=m"(current_task->fp_state));
            __asm__ volatile("fxrstor %0" :: "m"(next->fp_state));
        }
        gdt_set_tls(next->linux32.tls);
        current_task = next;
        current_task->state = TASK_RUNNING;
        tss.esp0 = current_task->kernel_stack_top;
        paging_switch_directory(current_task->page_directory);
        deliver_one_signal(current_task);
        return current_task->kernel_esp;
    }

    for (int i = 0; i < MAX_TASKS; i++)
        if (tasks[i].state == TASK_ZOMBIE) task_reap(&tasks[i]);
    paging_switch_directory(kernel_pd);
    current_task = NULL;
    return 0;
}

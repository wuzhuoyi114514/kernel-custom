#ifndef TASK_H
#define TASK_H

#include <stdint.h>
#include "fd.h"
#include "vfs.h"

struct elf_image;

/* Task state */
typedef enum {
    TASK_UNUSED = 0,
    TASK_READY,            /* runnable, waiting for CPU */
    TASK_RUNNING,          /* currently executing */
    TASK_WAITING,          /* blocked waiting for a child to exit */
    TASK_UNINTERRUPTIBLE,  /* blocked on a resource (pipe), cannot be signalled */
    TASK_INIT_WAIT,       /* PID 1 timed event wait */
    TASK_ZOMBIE            /* exited, not yet reaped */
} task_state_t;

/* Syscall register frame pushed onto the kernel stack by the asm entry point.
   This mirrors the layout: gs fs es ds pusha eip cs eflags user_esp user_ss */
struct syscall_regs {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp_dummy;
    uint32_t ebx, edx, ecx, eax;
    uint32_t eip, cs, eflags, user_esp, user_ss;
};

/* Task Control Block */
typedef struct task {
    uint32_t pid;
    uint32_t parent_pid;
    uint32_t init_owner, init_deadline;
    char name[32];              /* executable basename, inherited across fork */
    task_state_t state;
    uint32_t exit_status;
    uint32_t exit_signal;
    uint32_t *page_directory;     /* Task-private page directory */
    uint32_t kernel_esp;          /* Saved kernel stack pointer for context switch */
    uint32_t kernel_stack_top;    /* Top of allocated 4KB kernel stack */
    uint32_t entry_point;         /* User program entry point */
    struct {
        bool active;
        uint32_t brk_min, brk, tls;
    } linux32;
    uint8_t fp_state[512] __attribute__((aligned(16)));
    uint32_t user_stack_top;      /* User stack top */
    uint32_t waiting_for_pid;     /* pid of child we are waiting on (0 = none) */
    bool     waiting_is_waitpid;  /* true when blocked in waitpid (vs sys_exec) */
    bool     collected;
    uint32_t signal_handlers[32]; /* per-signal handlers (0=DFL, 1=IGN, else user fn) */
    uint32_t signal_pending;      /* pending signal bitmask */
    bool     signal_delivering;   /* currently inside a user signal handler */
    struct syscall_regs signal_saved; /* frame saved across a signal handler */
    file_t **fd_table;            /* per-task fd table (NULL = use kernel default) */
    bool close_on_exec[FD_MAX];   /* descriptor flag, independent of shared file */
    vfs_node_t cwd_node;          /* cached current-working-directory node */
    char cwd_path[128];           /* textual cwd path */

    /* Wait-queue support (Linux 0.01 style). A task blocks by arming a
       kernel continuation and setting TASK_UNINTERRUPTIBLE. */
    struct task *wait_next;       /* next task in the wait queue */
    bool     blocked;             /* 1 while the saved frame is a continuation */
    struct syscall_regs block_frame; /* iret frame that re-enters the kernel */
    uint32_t cont_esp;            /* kernel stack pointer for the continuation */
    uint32_t cont_ip;             /* kernel continuation entry point */
} task_t;

/* Signal constants (values match userland include/signal.h) */
#define SIG_DFL 0u
#define SIG_IGN 1u

#define MAX_TASKS 16
#define KERNEL_STACK_SIZE 4096

/* Global task table */
extern task_t tasks[MAX_TASKS];
extern task_t *current_task;

/* API */
int task_create(uint32_t entry_point, uint32_t *page_directory, uint32_t user_stack_top);
int task_create_elf(const struct elf_image *image, uint32_t *pd, const char *path);
void task_set_image(task_t *task, const struct elf_image *image);
void task_fp_init(void);
void gdt_set_tls(uint32_t base);
uint32_t alloc_user_stack(uint32_t *pd, uint32_t stack_top);
int elf_build_stack(uint32_t *pd, const struct elf_image *image, const char *path,
                    char *const argv[], char *const envp[], bool user_args, uint32_t *sp);
unsigned linux_dispatch(struct syscall_regs *regs);
static inline int task_wait_status(const task_t *parent, const task_t *child) {
    if (!parent->linux32.active) return (int)child->exit_status;
    if (child->exit_signal) return (int)child->exit_signal;
    return (int)((child->exit_status & 255u) << 8);
}
uint32_t task_fault(uint32_t signal);
void task_exit(uint32_t status);
void task_reap(task_t *child);
void task_reap_collected(void);
uint32_t do_schedule(void);

/* Returns the pid of the most recently created task, or 0 if none. */
uint32_t task_last_created_pid(void);
void task_set_name(uint32_t pid, const char *path);

/* Force-terminate a task (used by do_kill default actions). */
void task_terminate(uint32_t pid, uint32_t status);

/* fork() syscall implementation. */
int do_fork(struct syscall_regs *regs);

/* Linux 0.01-style wait queues. sleep_on() links current_task onto `p` and
   blocks it with a kernel continuation at cont_ip; returns non-zero (the
   next kernel_esp to hand to boot.s) when another task was scheduled, or 0
   when the block was aborted because no task is runnable. wake_up() makes
   every task queued on `p` runnable again. */
uint32_t sleep_on(task_t **p, uint32_t cont_ip);
void wake_up(task_t **p);

/* boot.s: iret'd into from block_frame; restores the kernel stack and
   calls the continuation (cont_ip). */
extern void kernel_block_trampoline(void);

#endif

#ifndef TASK_H
#define TASK_H

#include <stdint.h>

/* Task state */
typedef enum {
    TASK_UNUSED = 0,
    TASK_READY,      /* runnable, waiting for CPU */
    TASK_RUNNING,    /* currently executing */
    TASK_WAITING,    /* blocked waiting for a child to exit */
    TASK_ZOMBIE      /* exited, not yet reaped */
} task_state_t;

/* Task Control Block */
typedef struct task {
    uint32_t pid;
    task_state_t state;
    uint32_t exit_status;
    uint32_t *page_directory;     /* Task-private page directory */
    uint32_t kernel_esp;          /* Saved kernel stack pointer for context switch */
    uint32_t kernel_stack_top;    /* Top of allocated 4KB kernel stack */
    uint32_t entry_point;         /* User program entry point */
    uint32_t user_stack_top;      /* User stack top */
    uint32_t waiting_for_pid;     /* pid of child we are waiting on (0 = none) */
} task_t;

/* Syscall register frame pushed onto the kernel stack by the asm entry point.
   This mirrors the layout: gs fs es ds pusha eip cs eflags user_esp user_ss */
struct syscall_regs {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp_dummy;
    uint32_t ebx, edx, ecx, eax;
    uint32_t eip, cs, eflags, user_esp, user_ss;
};

#define MAX_TASKS 16
#define KERNEL_STACK_SIZE 4096

/* Global task table */
extern task_t tasks[MAX_TASKS];
extern task_t *current_task;

/* API */
int task_create(uint32_t entry_point, uint32_t *page_directory, uint32_t user_stack_top);
void task_exit(uint32_t status);
uint32_t do_schedule(void);

/* Returns the pid of the most recently created task, or 0 if none. */
uint32_t task_last_created_pid(void);

#endif

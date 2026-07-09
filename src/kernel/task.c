#include "task.h"
#include "gdt.h"
#include "memory.h"
#include "debug.h"

task_t tasks[MAX_TASKS];
task_t *current_task = NULL;
static uint32_t next_pid = 1;

extern struct tss_entry tss;

/* Build a fake interrupt frame on the kernel stack so that
   when the scheduler context-switches to this task for the first time,
   popping registers + iret will jump to user mode. */
static void setup_kernel_stack(task_t *t, uint32_t entry, uint32_t user_stack_top)
{
    uint32_t *sp = (uint32_t *)t->kernel_stack_top;

    *(--sp) = 0x23;          /* user SS */
    *(--sp) = user_stack_top; /* user ESP */
    *(--sp) = 0x202;         /* EFLAGS (IF=1) */
    *(--sp) = 0x1B;          /* user CS */
    *(--sp) = entry;         /* user EIP */

    *(--sp) = 0; /* edi */
    *(--sp) = 0; /* esi */
    *(--sp) = 0; /* ebp */
    *(--sp) = 0; /* orig_esp */
    *(--sp) = 0; /* ebx */
    *(--sp) = 0; /* edx */
    *(--sp) = 0; /* ecx */
    *(--sp) = 0; /* eax */

    *(--sp) = 0x23; /* gs */
    *(--sp) = 0x23; /* fs */
    *(--sp) = 0x23; /* es */
    *(--sp) = 0x23; /* ds */

    t->kernel_esp = (uint32_t)sp;
}

/* Allocate a separate physical page for the user stack and map it into
   the task's private address space at the fixed user stack window. */
static uint32_t alloc_user_stack(uint32_t *page_directory, uint32_t stack_top)
{
    uint32_t phys = pmm_alloc_frame();
    uint32_t stack_base = stack_top - USER_STACK_SIZE;

    if (phys == 0) {
        dbg_msg("task", "user stack alloc failed");
        return 0;
    }

    if (!paging_map_user_page(page_directory, stack_base, phys)) {
        pmm_free_frame(phys);
        dbg_msg("task", "user stack map failed");
        return 0;
    }

    memset((void *)phys, 0, USER_STACK_SIZE);
    return stack_top;
}

int task_create(uint32_t entry_point, uint32_t *page_directory, uint32_t user_stack_top)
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

    uint32_t ustk = alloc_user_stack(page_directory, user_stack_top);
    if (ustk == 0) {
        kfree(kstack);
        return -1;
    }

    t->pid = next_pid++;
    t->state = TASK_READY;
    t->exit_status = 0;
    t->page_directory = page_directory;
    t->entry_point = entry_point;
    t->user_stack_top = ustk;
    t->kernel_stack_top = (uint32_t)kstack + KERNEL_STACK_SIZE;
    t->waiting_for_pid = 0;

    setup_kernel_stack(t, entry_point, ustk);

    dbg_kv("task", "created pid", t->pid);
    return 0;
}

uint32_t task_last_created_pid(void)
{
    return (next_pid > 1) ? (next_pid - 1) : 0;
}

void task_exit(uint32_t status)
{
    if (current_task) {
        current_task->exit_status = status;
        current_task->state = TASK_ZOMBIE;
        dbg_kv("task", "exit pid", current_task->pid);

        /* Wake up any task blocked waiting for this pid.
           A waiter with waiting_for_pid == 0 means "wait for any child". */
        for (int i = 0; i < MAX_TASKS; i++) {
            if (tasks[i].state == TASK_WAITING) {
                if (tasks[i].waiting_for_pid == 0 ||
                    tasks[i].waiting_for_pid == current_task->pid) {
                    tasks[i].state = TASK_READY;
                    tasks[i].waiting_for_pid = current_task->pid;
                    tasks[i].exit_status = status;

                    /* Write the child's exit status into the waiter's saved
                       regs->eax so that sys_exec() returns it to user space. */
                    if (tasks[i].kernel_esp) {
                        struct syscall_regs *r =
                            (struct syscall_regs *)tasks[i].kernel_esp;
                        r->eax = status;
                    }

                    dbg_kv("task", "wake waiter", tasks[i].pid);
                }
            }
        }
    }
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

static void reap_zombies(void)
{
    for (int i = 0; i < MAX_TASKS; i++) {
        if (tasks[i].state == TASK_ZOMBIE) {
            if (tasks[i].kernel_stack_top) {
                uint8_t *base = (uint8_t *)(tasks[i].kernel_stack_top - KERNEL_STACK_SIZE);
                kfree(base);
            }
            paging_destroy_user_directory(tasks[i].page_directory);
            tasks[i].state = TASK_UNUSED;
            tasks[i].page_directory = 0;
            tasks[i].kernel_stack_top = 0;
            tasks[i].kernel_esp = 0;
            tasks[i].user_stack_top = 0;
            tasks[i].pid = 0;
        }
    }
}

uint32_t do_schedule(void)
{
    if (current_task && current_task->state == TASK_RUNNING) {
        current_task->state = TASK_READY;
    }

    task_t *next = pick_next();
    if (next) {
        current_task = next;
        current_task->state = TASK_RUNNING;
        tss.esp0 = current_task->kernel_stack_top;
        paging_switch_directory(current_task->page_directory);
        return current_task->kernel_esp;
    }

    reap_zombies();
    paging_switch_directory(kernel_pd);
    current_task = NULL;
    return 0;
}

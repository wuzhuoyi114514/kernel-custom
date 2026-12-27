#ifndef AG_KERNEL64_H
#define AG_KERNEL64_H
#include <memory.h>
#include <string.h>
#include <errno.h>
#include <io.h>
#include <vfs.h>
#include <syscall.h>

#define PAGE 4096UL
#define DOWN(x) ((x) & -PAGE)
#define UP(x) DOWN((x) + (PAGE - 1))
#define LOW_BASE (4UL << 20)
#define LOW_END (64UL << 20)
#define USER_MIN (1UL << 39)
#define USER_END (2UL << 39)
#define STACK_SIZE (1024UL * 1024)
#define MAX_CPU 16
#define MAX_TASKS 128
#define MAX_FD 256
#define MAX_GROUPS 32
#define PATH_LEN 256
#define HZ 100
#define TIMER 0x40
#define FLUSH 0x41
#define USER_MSI 0x42
#define CALL 0x80
#define LINUX_CALL 256
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

/* entry.asm saves the same frame for exceptions, interrupts and syscalls. */
struct frame {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rdi, rsi, rbp, rdx, rcx, rbx, rax;
    uint64_t vector, error, rip, cs, flags, rsp, ss;
};
_Static_assert(sizeof(struct frame) == 176, "trap frame layout");
struct mm;
struct file;
bool display_active(void);
bool display_readable(struct file *);
struct sig_action {
    uintptr_t handler, flags, restorer, mask;
};
struct sig_stack {
    uintptr_t base, flags, size;
};
struct process {
    int pid, parent, threads, status;
    struct mm *mm;
    struct sig_action actions[64];
    bool cloexec[MAX_FD];
    int pgid, sid, exit_signal;
    /* uid/gid are the effective IDs used by permission checks. */
    unsigned umask, uid, gid, ruid, rgid, suid, sgid;
    unsigned ngroups, groups[MAX_GROUPS];
    int login_session, init_owner;
    bool linux_abi, exiting, no_new_privs;
    uint64_t alarm;
    char tty_reply[64];
    unsigned tty_pending;
    struct file *files[MAX_FD];
    char cwd[PATH_LEN], name[PATH_LEN];
};

enum state {
    READY,
    RUNNING,
    SLEEPING,
    WAIT_CHILD,
    WAIT_JOIN,
    WAIT_INPUT,
    WAIT_PIPE,
    ZOMBIE,
    WAIT_FUTEX,
    WAIT_EVENT,
    WAIT_SIGNAL,
    STOPPED
};
struct task {
    struct frame regs;
    _Alignas(16) uint8_t fp[512];
    struct process *proc;
    struct task *next;
    int tid, status;
    enum state state;
    uint64_t deadline, runtime, stack;
    void *channel;
    unsigned slice;
    uintptr_t fs_base, clear_tid, set_tid, robust;
    uint64_t blocked, pending, saved_mask, event_deadline;
    struct sig_stack altstack;
    unsigned futex_bits;
    bool restore_mask, event_retry;
    int sender, fault_signal;
    uintptr_t fault_address;
};
struct cpu {
    struct task *current;
    unsigned apic, online, flush;
    uint64_t interrupts, switches, preemptions;
    uintptr_t top, user_sp;
};
extern struct cpu cpus[MAX_CPU];
extern unsigned ncpu;
extern uint64_t ticks, total_pages, free_pages, heap_pages, max_phys, demand_faults, cow_faults,
    cow_copies;
extern uint64_t kernel_root[512];
extern char boot_cmdline[];
static inline void activate(uint64_t *root) {
    __asm__ volatile("mov %0,%%cr3" ::"r"(root) : "memory");
}
void print(const char *, ...);
int format(char *, size_t, const char *, ...);
_Noreturn void panic64(const char *msg);
void console_bytes(const char *, unsigned);
void terminal_bytes(struct process *, const char *, unsigned);
void poll_input(void);
void user_pci_init(const struct multiboot_info *);
void user_pci_interrupt(void);
void gpu_init(void);
long gpu_scale(struct task *);
void audio_init(void);
void audio_tick(void);
void memory_start(struct multiboot_info *);
void *alloc_pages(size_t count);
void *alloc_user_page(void);
void set_tls(uintptr_t);
long linux_vm(struct task *);
long linux_file(struct task *);
long linux_call(struct task *);
long linux_signal(struct task *);
long linux_process(struct task *);
int deliver_signal(struct task *);
void send_signal(struct task *, int, int);
void notify_process(int, int, int);
bool may_signal(const struct process *, const struct process *, int);
void robust_exit(struct task *);
long futex_wake(struct task *, uintptr_t, unsigned, unsigned);
void resume_task(struct task *, long);
extern struct task *tasks[MAX_TASKS];
void file_exec(struct process *);
int file_mapping(struct process *, unsigned, vfs_node_t *);
bool flush_mappings(unsigned ino, bool unused_only);
bool in_group(const struct process *, unsigned);
bool clear_setid(struct process *, vfs_node_t *);
void random_bytes(void *, size_t);
uint64_t realtime_ticks(void);
long timeout_ticks(struct task *, uintptr_t, bool, uint64_t *);
void page_put(void *page);
void page_ref(void *page);
unsigned page_refs(void *page);
void cpu_start(struct multiboot_info *);
void kernel_lock(struct cpu *);
void kernel_unlock(void);
void tlb_flush(uint64_t *root);
void eoi(void);
struct cpu *this_cpu(void);
_Noreturn void idle(uintptr_t top);

struct mm *vm_new(void);
struct mm *vm_clone(struct mm *);
void vm_free(struct mm *);
uint64_t *vm_root(struct mm *);
bool fault(struct mm *, uintptr_t, unsigned error);
bool user_range(struct mm *, uintptr_t, size_t, bool write);
bool user_string(struct mm *, uintptr_t, char *, size_t);
bool executable(struct mm *, uintptr_t);
uintptr_t vm_stack(struct mm *);
void vm_unstack(struct mm *, uintptr_t);
long vm_call(struct task *);
int load_image(struct task *, const char *, uintptr_t, uintptr_t);

void fs_start(struct multiboot_info *, int);
int lookup(struct process *, const char *, vfs_node_t *);
bool permitted(struct process *, const vfs_node_t *, unsigned);
bool path_from(struct process *, uintptr_t, char *);
void file_init(struct process *);
void file_inherit(struct process *, struct process *);
void file_release(struct process *);
long file_call(struct task *);
unsigned proc_report(char *, size_t, const char *);
void block(struct task *, enum state, void *);
void wake(enum state, void *);
void start_init(const char *);
void fp_reset(struct task *);
#endif

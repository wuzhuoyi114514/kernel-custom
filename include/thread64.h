#ifndef AG_THREAD64_H
#define AG_THREAD64_H
#include <syscall.h>

/* Native x86-64 ABI. A thread shares its process's mm, cwd and descriptors.
 * A successful join returns the tid and consumes the exit status once. */
#define SYS_THREAD_CREATE 62
#define SYS_THREAD_JOIN 63
#define SYS_GETTID 64
#define SYS_GETCPU 65
#define SYS_SCHED_INFO 66
#define SYS_GPU_SCALE 67
struct sched_info {
    uint64_t cpus, ticks, preemptions, free_pages, demand_faults, cow_faults, cow_copies;
};
#ifndef __KERNEL__
typedef int (*thread_fn)(void *);
static __attribute__((noreturn)) void thread_entry(thread_fn fn, void *arg) {
    sys_exit(fn(arg));
    __builtin_unreachable();
}
static inline int thread_create(thread_fn fn, void *arg) {
    int tid;
    __asm__ volatile("int $0x80"
                     : "=a"(tid)
                     : "a"(SYS_THREAD_CREATE), "b"(thread_entry), "c"(fn), "d"(arg)
                     : "memory");
    return tid;
}
static inline int thread_join(int tid, int *status) {
    int ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(SYS_THREAD_JOIN), "b"(tid), "c"(status)
                     : "memory");
    return ret;
}
static inline int gettid(void) {
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(SYS_GETTID) : "memory");
    return ret;
}
static inline int getcpu(void) {
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(SYS_GETCPU) : "memory");
    return ret;
}
static inline int sched_info(struct sched_info *info) {
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(SYS_SCHED_INFO), "b"(info) : "memory");
    return ret;
}
#endif
#endif

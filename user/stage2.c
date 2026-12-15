/* Exercise the native ABI in ring 3. In particular, no worker yields until
 * every worker has run. A cooperative scheduler cannot finish this test. */
#include <thread64.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <stdio.h>
#include <fcntl.h>
#include <time.h>
#include <errno.h>

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            printf("stage2 FAIL line %d\n", __LINE__);                                             \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)
#define PAGE 4096u
#define MAX_WORKERS 36
static unsigned ready, release, cpu_mask, progress[MAX_WORKERS];
static uintptr_t stacks[MAX_WORKERS];
static int owner;
static int worker(void *arg) {
    unsigned id = (uintptr_t)arg;
    volatile unsigned local = id + 41;
    stacks[id] = (uintptr_t)&local;
    int tid = gettid();
    __atomic_fetch_or(&cpu_mask, 1u << getcpu(), __ATOMIC_RELAXED);
    unsigned token = id + 1234, restored;
    __asm__ volatile("movd %0,%%xmm15" ::"r"(token) : "xmm15");
    __atomic_fetch_add(&ready, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&release, __ATOMIC_ACQUIRE)) {
        progress[id]++;
        __asm__ volatile("pause" ::: "memory");
    }
    __asm__ volatile("movd %%xmm15,%0" : "=r"(restored));
    if (restored != token) return -1;
    sys_yield();
    if (local != id + 41 || owner != getpid() || tid == owner || tid != gettid()) return -1;
    return id + 10;
}
static int threading(void) {
    int tids[MAX_WORKERS], status;
    struct sched_info a, b;
    CHECK(!sched_info(&a) && a.cpus && a.cpus <= 16);
    unsigned count = a.cpus * 2 + 2;
    owner = getpid();
    CHECK(owner == gettid());
    for (unsigned i = 0; i < count; i++) {
        tids[i] = thread_create(worker, (void *)(uintptr_t)i);
        CHECK(tids[i] > 0);
    }
    while (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) < count)
        sys_yield();
    CHECK(fork() == -EBUSY);
    struct timespec delay = {0, 90000000};
    CHECK(!nanosleep(&delay, NULL));
    __atomic_store_n(&release, 1, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < count; i++) {
        CHECK(thread_join(tids[i], &status) == tids[i] && status == (int)i + 10);
        CHECK(progress[i]);
        for (unsigned j = 0; j < i; j++)
            CHECK(stacks[j] != stacks[i]);
    }
    CHECK(thread_join(tids[0], NULL) == -ECHILD);
    CHECK(!sched_info(&b) && b.ticks >= a.ticks + 9 && b.preemptions > a.preemptions);
    printf("threads=%d cpumask=%x preemptions=%d\n", count, cpu_mask,
           (int)(b.preemptions - a.preemptions));
    CHECK(cpu_mask == ((1u << a.cpus) - 1));
    return 0;
}
static int memory(int large) {
    struct sched_info a, b, c;
    unsigned n = large ? 144 * 1024 * 1024 : 4 * 1024 * 1024;
    CHECK(!sched_info(&a));
    volatile unsigned char *p =
        mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED && (uintptr_t)p > UINT32_MAX);
    CHECK(!sched_info(&b) && b.free_pages + 2 >= a.free_pages);
    for (unsigned i = 0; i < n; i += PAGE) {
        CHECK(!p[i]);
        p[i] = (unsigned char)(i / PAGE + 1);
    }
    CHECK(!sched_info(&c) && c.demand_faults >= b.demand_faults + n / PAGE);
    CHECK(c.free_pages + n / PAGE <= b.free_pages);
    for (unsigned i = 0; i < n; i += PAGE)
        CHECK(p[i] == (unsigned char)(i / PAGE + 1));
    printf("demand mapped=%d MiB pages=%d\n", n >> 20, n / PAGE);
    int fd = open("/dev/zero", O_RDONLY);
    CHECK(fd >= 0);
    int pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        CHECK(!sched_info(&a) && a.free_pages + 256 > c.free_pages);
        CHECK(p[0] == 1 && p[PAGE] == 2);
        p[0] = 91;
        CHECK(read(fd, (void *)(p + PAGE), 1) == 1 && !p[PAGE] && p[0] == 91);
        CHECK(!sched_info(&b) && b.cow_copies >= a.cow_copies + 2);
        sys_exit(37);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && status == 37);
    CHECK(!close(fd) && p[0] == 1 && p[PAGE] == 2);
    CHECK(!sched_info(&a));
    p[0] = 32;
    CHECK(!sched_info(&b) && b.cow_faults > a.cow_faults && b.cow_copies == a.cow_copies);
    CHECK(!munmap((void *)p, n));
    CHECK(!sched_info(&b) && b.free_pages >= c.free_pages + n / PAGE - 4);
    CHECK(write(1, (void *)p, 1) == -EFAULT);
    puts("COW copyout, parent isolation and reclaim OK");
    return 0;
}
static int munmap_lengths(void) {
    /* The native mmap ABI accepts 32-bit lengths. Page rounding gives us a
     * sparse 4 GiB area without allocating 4 GiB of physical memory. */
    const size_t four_gib = (size_t)UINT32_MAX + 1;
    unsigned char *p = mmap(NULL, UINT32_MAX, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED);
    p[0] = 17;
    p[UINT32_MAX - 1] = 29;
    CHECK(munmap(p, four_gib + 1) == -EINVAL);
    CHECK(munmap(p, 0) == -EINVAL);
    CHECK(munmap(p + 1, PAGE) == -EINVAL);
    CHECK(munmap(p, UINT64_MAX) == -EINVAL);
    CHECK(munmap(p, UINT64_MAX - (PAGE - 1)) == -EINVAL);
    CHECK(munmap((void *)(UINTPTR_MAX - (PAGE - 1)), PAGE) == -EINVAL);
    CHECK(p[0] == 17 && p[UINT32_MAX - 1] == 29);
    CHECK(!munmap(p, four_gib));
    CHECK(write(1, p, 1) == -EFAULT && write(1, p + UINT32_MAX - 1, 1) == -EFAULT);
    puts("64-bit munmap lengths and bounds OK");
    return 0;
}
/* A second CPU may retain the translation until the unmap IPI. Touch a
 * replacement mapping at the same VA only after the owner publishes it. */
static unsigned phase;
static int observer(void *arg) {
    volatile unsigned *v = arg;
    unsigned old = *v;
    __atomic_store_n(&phase, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&phase, __ATOMIC_ACQUIRE) == 1)
        __asm__ volatile("pause");
    return old == 113 && *v == 227 ? 73 : 1;
}
static int mapping_changes(void) {
    struct sched_info a, b;
    int status;
    CHECK(!sched_info(&a));
    unsigned *v = mmap(NULL, 3 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(v != MAP_FAILED);
    v[0] = 11;
    v[PAGE / 4] = 113;
    v[2 * PAGE / 4] = 22;
    int tid = thread_create(observer, v + PAGE / 4);
    CHECK(tid > 0);
    while (!__atomic_load_n(&phase, __ATOMIC_ACQUIRE))
        sys_yield();
    CHECK(!munmap(v + PAGE / 4, PAGE));
    CHECK(write(1, v + PAGE / 4, 1) == -EFAULT);
    unsigned *mid = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(mid == v + PAGE / 4 && *mid == 0);
    *mid = 227;
    __atomic_store_n(&phase, 2, __ATOMIC_RELEASE);
    CHECK(thread_join(tid, &status) == tid && status == 73);
    CHECK(v[0] == 11 && v[2 * PAGE / 4] == 22);
    CHECK(!munmap(v, PAGE) && !munmap(mid, PAGE) && !munmap(v + 2 * PAGE / 4, PAGE));
    unsigned *ro = mmap(NULL, PAGE, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(ro != MAP_FAILED && !*ro);
    int zero = open("/dev/zero", O_RDONLY);
    CHECK(zero >= 0 && read(zero, ro, 1) == -EFAULT);
    CHECK(!close(zero) && !munmap(ro, PAGE));
    unsigned char *heap = sbrk(3 * PAGE);
    CHECK(heap != (void *)-1 && heap[2 * PAGE] == 0);
    heap[2 * PAGE] = 67;
    CHECK(sbrk(-3 * (intptr_t)PAGE) == heap + 3 * PAGE && sbrk(0) == heap);
    CHECK(!sched_info(&b) && a.free_pages == b.free_pages);
    puts("partial unmap, shared TLB and brk reclaim OK");
    return 0;
}
static int processes(void) {
    int status;
    struct sched_info before, after;
    CHECK(!sched_info(&before));
    for (int round = 0; round < 20; round++) {
        int fds[2];
        CHECK(!pipe(fds));
        int child = fork();
        CHECK(child >= 0);
        if (!child) {
            close(fds[0]);
            CHECK(write(fds[1], &round, sizeof(round)) == sizeof(round));
            sys_exit(round + 5);
        }
        close(fds[1]);
        int value = -1;
        CHECK(read(fds[0], &value, sizeof(value)) == sizeof(value) && value == round);
        CHECK(!read(fds[0], &value, sizeof(value)));
        close(fds[0]);
        CHECK(waitpid(child, &status, 0) == child && status == round + 5);
    }
    CHECK(!sched_info(&after) && after.free_pages == before.free_pages);
    puts("pipe blocking and process reap OK");
    return 0;
}
/* Run deliberately invalid user accesses in disposable children. */
static int isolation(void) {
    int status;
    for (int test = 0; test < 3; test++) {
        int pid = fork();
        CHECK(pid >= 0);
        if (!pid) {
            int prot = test == 0 ? PROT_READ : PROT_READ | PROT_WRITE;
            volatile unsigned char *page =
                mmap(NULL, PAGE, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            CHECK(page != MAP_FAILED && !*page);
            if (test == 0) *page = 1;
            if (test == 1) {
                CHECK(!munmap((void *)page, PAGE));
                (void)*page;
            }
            if (test == 2) {
                *page = 0xc3; /* ret, on a non-executable mapping */
                ((void (*)(void))page)();
            }
            sys_exit(1);
        }
        CHECK(waitpid(pid, &status, 0) == pid && status == 139);
    }
    puts("read-only, unmapped and NX faults isolated OK");
    return 0;
}
int main(int argc, char **argv) {
    CHECK(sizeof(void *) == 8 && (uintptr_t)argv > UINT32_MAX);
    if (argc > 1 && !strcmp(argv[1], "faults")) return isolation();
    if (argc > 1 && !strcmp(argv[1], "munmap")) return munmap_lengths();
    CHECK(!munmap_lengths());
    CHECK(!memory(argc > 1 && !strcmp(argv[1], "large")));
    CHECK(!threading());
    CHECK(!mapping_changes());
    CHECK(!processes());
    puts("stage2 PASS");
    return 0;
}

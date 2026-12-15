#include "kernel.h"

struct cpu cpus[MAX_CPU];
unsigned ncpu = 1;
static volatile uint32_t *lapic;
static uint32_t period;
static unsigned started, locked;
static struct {
    uint16_t lo, selector, type, mid;
    uint32_t hi, zero;
} idt[256];
struct descriptor {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));
struct tss {
    uint32_t reserved;
    uint64_t rsp[3], unused, ist[7], unused2;
    uint16_t unused3, iomap;
} __attribute__((packed));
static struct tss tss[MAX_CPU];
static _Alignas(16) char emergency[MAX_CPU][8192];
static uint64_t gdt[MAX_CPU][7];
extern uintptr_t vectors[256];
extern void load_tables(struct descriptor *, struct descriptor *);
extern char ap_begin[], ap_args[], ap_end[];

static uint64_t read_msr(unsigned msr) {
    uint32_t hi, lo;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (uint64_t)hi << 32 | lo;
}
static void write_msr(unsigned msr, uint64_t val) {
    __asm__ volatile("wrmsr" ::"c"(msr), "a"((uint32_t)val), "d"((uint32_t)(val >> 32)));
}
extern void linux_entry(void);
void set_tls(uintptr_t base) {
    write_msr(0xc0000100, base);
}
static uint32_t read_apic(unsigned reg) {
    return lapic[reg / 4];
}
static void write_apic(unsigned reg, uint32_t value) {
    lapic[reg / 4] = value;
    (void)read_apic(0x20);
}
void eoi(void) {
    write_apic(0xb0, 0);
}
struct cpu *this_cpu(void) {
    unsigned id = read_apic(0x20) >> 24;
    for (unsigned i = 0; i < ncpu; i++)
        if (cpus[i].apic == id) return &cpus[i];
    panic64("unknown CPU");
}
static void ipi(unsigned id, unsigned msg) {
    for (unsigned i = 0; i < 1000000; i++) {
        if (!(read_apic(0x300) & 0x1000)) {
            write_apic(0x310, id << 24);
            write_apic(0x300, msg);
            return;
        }
        __asm__ volatile("pause");
    }
    panic64("LAPIC delivery timeout");
}

/* All shared kernel state is protected by this lock with IF clear. A CPU
 * waiting at the gate must acknowledge invalidations even with IPIs masked. */
static void acknowledge(struct cpu *c) {
    if (__atomic_load_n(&c->flush, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("mov %%cr3,%%rax; mov %%rax,%%cr3" ::: "rax", "memory");
        __atomic_store_n(&c->flush, 0, __ATOMIC_RELEASE);
    }
}
void kernel_lock(struct cpu *c) {
    for (;;) {
        acknowledge(c);
        if (!__atomic_exchange_n(&locked, 1, __ATOMIC_ACQUIRE)) return;
        __asm__ volatile("pause");
    }
}
void kernel_unlock(void) {
    __atomic_store_n(&locked, 0, __ATOMIC_RELEASE);
}
void tlb_flush(uint64_t *root) {
    struct cpu *self = this_cpu();
    for (unsigned i = 0; i < ncpu; i++) {
        struct cpu *c = &cpus[i];
        if (!c->current || vm_root(c->current->proc->mm) != root) continue;
        if (c == self) {
            activate(root);
            continue;
        }
        __atomic_store_n(&c->flush, 1, __ATOMIC_RELEASE);
        ipi(c->apic, FLUSH);
    }
    for (unsigned i = 0; i < ncpu; i++)
        while (__atomic_load_n(&cpus[i].flush, __ATOMIC_ACQUIRE))
            __asm__ volatile("pause");
}

/* Channel 2 provides a common reference for the local timer and INIT/SIPI. */
static void delay(unsigned us) {
    unsigned count = 1193182ULL * us / 1000000;
    uint8_t old = inb(0x61);
    outb(0x61, old & ~3);
    outb(0x43, 0xb0);
    outb(0x42, count);
    outb(0x42, count >> 8);
    outb(0x61, (old & ~2) | 1);
    unsigned n = 10000000;
    while (!(inb(0x61) & 32) && --n)
        __asm__ volatile("pause");
    outb(0x61, old);
    if (!n) panic64("PIT timeout");
}
static void setup(struct cpu *cpu) {
    unsigned i = cpu - cpus;
    struct tss *t = &tss[i];
    uintptr_t base = (uintptr_t)t;
    t->rsp[0] = cpu->top;
    t->ist[0] = (uintptr_t)emergency[i] + sizeof(emergency[i]);
    t->iomap = sizeof(*t);
    uint64_t *g = gdt[i];
    g[1] = 0x00af9b000000ffffUL;
    g[2] = 0x00cf93000000ffffUL;
    g[3] = 0x00cff3000000ffffUL;
    g[4] = 0x00affb000000ffffUL;
    g[5] =
        (sizeof(*t) - 1) | ((base & 0xffffff) << 16) | (0x89UL << 40) | ((base & 0xff000000) << 32);
    g[6] = base >> 32;
    struct descriptor gd = {sizeof(gdt[i]) - 1, (uintptr_t)g};
    struct descriptor id = {sizeof(idt) - 1, (uintptr_t)idt};
    load_tables(&gd, &id);
    _Static_assert(offsetof(struct cpu, user_sp) == offsetof(struct cpu, top) + 8, "syscall stack");
    write_msr(0xc0000102, (uintptr_t)&cpu->top);
    write_msr(0xc0000081, 8UL << 32); /* STAR, kernel CS and SS */
    write_msr(0xc0000082, (uintptr_t)linux_entry);
    write_msr(0xc0000084, 0x47700); /* mask TF, IF, DF, IOPL, NT and AC */
    write_msr(0xc0000080, read_msr(0xc0000080) | 1);
    /* Preserve the x87/SSE ABI with FXSAVE64. Keep AVX disabled. */
    uint64_t cr0, cr4;
    __asm__ volatile("mov %%cr0,%0; mov %%cr4,%1" : "=r"(cr0), "=r"(cr4));
    cr0 = (cr0 & ~12UL) | 0x10022;
    cr4 = (cr4 & ~((1UL << 18) | (1UL << 16))) | 0x600;
    __asm__ volatile("mov %0,%%cr0; mov %1,%%cr4; fninit" ::"r"(cr0), "r"(cr4) : "memory");
    write_msr(0x1b, read_msr(0x1b) | 0x800);
    write_apic(0xf0, 0x1ff);
    write_apic(0x80, 0);
    write_apic(0x350, 1 << 16);
    write_apic(0x360, 1 << 16);
    write_apic(0x3e0, 3); /* divide by 16 */
    write_apic(0x320, 1 << 16);
    if (!i) {
        write_apic(0x380, 0xffffffff);
        delay(1000000 / HZ);
        period = 0xffffffff - read_apic(0x390);
        if (period < 100) panic64("timer calibration");
    }
    write_apic(0x320, 0x20000 | TIMER);
    write_apic(0x380, period);
    __atomic_store_n(&cpu->online, 1, __ATOMIC_RELEASE);
}

static uint32_t u32(const void *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
static uint64_t u64(const void *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}
static const uint8_t *table(uint64_t addr) {
    if (!addr || addr > max_phys - 36) return NULL;
    const uint8_t *p = (void *)addr;
    uint32_t n = u32(p + 4);
    if (n < 36 || n > 1048576 || n > max_phys - addr) return NULL;
    uint8_t sum = 0;
    for (unsigned i = 0; i < n; i++)
        sum += p[i];
    return sum ? NULL : p;
}
static void enumerate(struct multiboot_info *mb) {
    if (!(mb->flags & MB_INFO_ACPI_RSDP)) return;
    const uint8_t *rsdp = mb->acpi_rsdp;
    unsigned size = rsdp[15] >= 2 && u64(rsdp + 24) ? 8 : 4;
    const uint8_t *root = table(size == 8 ? u64(rsdp + 24) : u32(rsdp + 16));
    if (!root || memcmp(root, size == 8 ? "XSDT" : "RSDT", 4)) return;
    for (unsigned i = 36; i + size <= u32(root + 4); i += size) {
        const uint8_t *m = table(size == 8 ? u64(root + i) : u32(root + i));
        if (!m || memcmp(m, "APIC", 4)) continue;
        unsigned len = u32(m + 4);
        for (unsigned j = 44; j + 2 <= len && ncpu < MAX_CPU;) {
            const uint8_t *r = m + j;
            if (r[1] < 2 || j + r[1] > len) break;
            j += r[1];
            unsigned id;
            if (!r[0] && r[1] >= 8 && (u32(r + 4) & 1))
                id = r[3];
            else if (r[0] == 9 && r[1] >= 16 && (u32(r + 8) & 1))
                id = u32(r + 4);
            else
                continue;
            if (id >= 255) continue;
            unsigned k = 0;
            while (k < ncpu && cpus[k].apic != id)
                k++;
            if (k == ncpu) cpus[ncpu++].apic = id;
        }
        break;
    }
}
static _Noreturn void secondary(struct cpu *c) {
    setup(c);
    while (!__atomic_load_n(&started, __ATOMIC_ACQUIRE))
        __asm__ volatile("pause");
    idle(c->top);
}
void cpu_start(struct multiboot_info *mb) {
    outb(0x21, 0xff);
    outb(0xa1, 0xff);
    for (unsigned i = 0; i < 256; i++) {
        uintptr_t a = vectors[i];
        idt[i].selector = 8;
        idt[i].type = i == CALL ? 0xee00 : 0x8e00;
        idt[i].lo = a;
        idt[i].mid = a >> 16;
        idt[i].hi = a >> 32;
    }
    idt[8].type |= 1; /* double fault on an independent stack */
    uint64_t msr = read_msr(0x1b);
    if (msr & 0x400) panic64("xAPIC mode required");
    write_msr(0x1b, msr | 0x800);
    lapic = (void *)DOWN(msr);
    cpus[0].apic = read_apic(0x20) >> 24;
    if ((mb->flags & (1u << 30)) && mb->ap_start_page) enumerate(mb);
    for (unsigned i = 0; i < ncpu; i++) {
        void *stack = alloc_pages(16);
        if (!stack) panic64("kernel stack");
        cpus[i].top = (uintptr_t)stack + 16 * PAGE;
    }
    setup(cpus);
    for (unsigned i = 1; i < ncpu; i++) {
        struct cpu *c = &cpus[i];
        uintptr_t page = mb->ap_start_page;
        if (ap_end - ap_begin > 4096 || page >= 0x100000 || page % PAGE) panic64("bad SIPI page");
        memcpy((void *)page, ap_begin, ap_end - ap_begin);
        uintptr_t *args = (void *)(page + (ap_args - ap_begin));
        args[0] = (uintptr_t)kernel_root;
        args[1] = c->top;
        args[2] = (uintptr_t)c;
        args[3] = (uintptr_t)secondary;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        ipi(c->apic, 0xc500);
        delay(10000);
        ipi(c->apic, 0x8500);
        for (unsigned retry = 0; retry < 2 && !__atomic_load_n(&c->online, __ATOMIC_ACQUIRE);
             retry++) {
            ipi(c->apic, 0x600 | (page >> 12));
            delay(200);
        }
        for (unsigned wait = 0; wait < 500 && !__atomic_load_n(&c->online, __ATOMIC_ACQUIRE);
             wait++)
            delay(1000);
        if (!__atomic_load_n(&c->online, __ATOMIC_ACQUIRE)) panic64("AP startup timeout");
    }
    print("SMP online=%u LAPIC timer=%u Hz\n", (uint64_t)ncpu, (uint64_t)HZ);
    __atomic_store_n(&started, 1, __ATOMIC_RELEASE);
}

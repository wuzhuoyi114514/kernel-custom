#include <stdint.h>
#include <stddef.h>
#include "string.h"
#include "apic.h"
#include "io.h"
#include "cpuid.h"
#include "memory.h"
#include "debug.h"

static volatile uint32_t *g_apic_base = (volatile uint32_t *)APIC_DEFAULT_PHYS;
static volatile uint32_t *g_ioapic_base = (volatile uint32_t *)IOAPIC_DEFAULT_PHYS;
static apic_isr_t g_timer_handler;
static int g_apic_x2;
int g_ioapic_enabled = 0;
extern void idt_set_gate(unsigned char num, unsigned int base, unsigned short sel, unsigned char flags);

static inline uint64_t msr_read(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return lo | ((uint64_t)hi << 32);
}

static inline void msr_write(uint32_t msr, uint64_t value)
{
    uint32_t lo = value & 0xFFFFFFFF;
    uint32_t hi = (value >> 32) & 0xFFFFFFFF;
    __asm__ __volatile__("wrmsr" : : "a"(lo), "d"(hi), "c"(msr));
}

static inline void io_wait(void)
{
    outb(0x80, 0);
}

uint32_t apic_read(uint32_t reg)
{
    if (g_apic_x2) return (uint32_t)msr_read(0x800u + reg / 16u);
    return g_apic_base[reg / 4];
}

void apic_write(uint32_t reg, uint32_t value)
{
    if (g_apic_x2) { msr_write(0x800u + reg / 16u, value); return; }
    g_apic_base[reg / 4] = value;
}

/* An APIC spurious interrupt has no in-service bit and needs no EOI. */
struct apic_interrupt_frame { uint32_t eip, cs, eflags; };
__attribute__((interrupt, target("general-regs-only")))
static void apic_spurious_handler(struct apic_interrupt_frame *frame)
{
    (void)frame;
}

void apic_prepare_pic_mode(void)
{
    /* UEFI does not establish the kernel's PIC delivery path. An enabled
     * LAPIC with masked LINT0 strands PIT IRQ0, so sti;hlt cannot wake to
     * poll USB input. Keep a globally disabled LAPIC disabled (direct PIC)
     * and normalize only the already-enabled local APIC. Call after paging
     * and before creating user page directories, with interrupts disabled. */
    cpuid_init();
    struct cpu_info *cpu = cpu_info_get();
    if (!cpu->has_apic || !cpu->has_msr) return;
    uint64_t base = msr_read(APIC_BASE_MSR);
    if (!(base & (1u << 11))) return;
    g_apic_x2 = !!(base & (1u << 10));
    if (!g_apic_x2) {
        uint64_t physical = base & 0xFFFFFF000ULL;
        if (!physical || physical >= 0x100000000ULL) {
            dbg_warn("apic", "local APIC MMIO above 4 GiB unsupported");
            return;
        }
        g_apic_base = (volatile uint32_t *)(uintptr_t)physical;
        page_map(kernel_pd, (uint32_t)physical, (uint32_t)physical,
                 PAGE_WRITE | PAGE_PCD | PAGE_PWT);
        paging_switch_directory(kernel_pd);
    }
    idt_set_gate(APIC_SPURIOUS_VECTOR,
                 (uint32_t)(uintptr_t)apic_spurious_handler, 0x08, 0x8E);
    uint32_t max_lvt = (apic_read(APIC_OFFSET_VER) >> 16) & 255u;
    /* Stop firmware local interrupt sources before enabling its SVR. The
     * kernel uses the PIT and 8259, not the firmware's APIC timer vectors. */
    apic_write(APIC_OFFSET_TIMER_LVT, APIC_LVT_MASKED);
    apic_write(APIC_OFFSET_LINT1_LVT, APIC_LVT_MASKED);
    if (max_lvt >= 3) apic_write(APIC_OFFSET_ERROR_LVT, APIC_LVT_MASKED);
    if (max_lvt >= 4) apic_write(APIC_OFFSET_PERF_LVT, APIC_LVT_MASKED);
    if (max_lvt >= 5) apic_write(APIC_OFFSET_THERMAL_LVT, APIC_LVT_MASKED);
    if (max_lvt >= 6) apic_write(APIC_OFFSET_CMCI, APIC_LVT_MASKED);
    apic_write(APIC_OFFSET_TPR, 0);
    apic_write(APIC_OFFSET_SVR, APIC_SVR_ENABLE | APIC_SPURIOUS_VECTOR);
    apic_write(APIC_OFFSET_LINT0_LVT, 7u << 8); /* active-high edge ExtINT */
    dbg_info("apic", "legacy PIC delivery via LINT0 enabled");
}

void apic_enable(void)
{
    uint64_t apic_base_msr = msr_read(APIC_BASE_MSR);
    apic_base_msr |= (1ULL << 11);
    msr_write(APIC_BASE_MSR, apic_base_msr);
}

void apic_eoi(void)
{
    apic_write(APIC_OFFSET_EOI, 0);
}

uint8_t apic_get_id(void)
{
    return (apic_read(APIC_OFFSET_ID) >> 24) & 0xFF;
}

uint32_t apic_get_base(void)
{
    return (uint32_t)(msr_read(APIC_BASE_MSR) & 0xFFFFFFFFFFFFF000ULL);
}

void apic_set_timer_handler(apic_isr_t handler)
{
    g_timer_handler = handler;
}

/* 定时器中断入口（由 apic_set_timer_freq() 注册的 IDT 门调用）：
 * 调上层注册的 handler，然后发 EOI。保留这个桩让
 * apic_set_timer_handler 设置的 handler 真正能被驱动。 */
static void apic_timer_isr_stub(void)
{
    if (g_timer_handler) {
        g_timer_handler();
    }
    apic_eoi();
}

void apic_set_timer_freq(uint32_t hz)
{
    uint32_t initial = 0;
    apic_write(APIC_OFFSET_TIMER_DCR, APIC_DCR_DIV_1);
    /* 用独立的向量 APIC_TIMER_VECTOR，避免与 PIC 的 0x20~0x27 撞车。
     * 注册 IDT 门，把 apic_timer_isr_stub 指上去。 */
    idt_set_gate(APIC_TIMER_VECTOR, (unsigned int)apic_timer_isr_stub, 0x08, 0x8E);
    /* Calibrate with the timer running (UNMASKED) so it actually counts. */
    apic_write(APIC_OFFSET_TIMER_LVT, APIC_TIMER_VECTOR | APIC_LVT_TIMER_MODE_PERIODIC);
    apic_write(APIC_OFFSET_TIMER_ICR, 0xFFFFFFFF);
    for (volatile int i = 0; i < 10000000; i++) { __asm__ __volatile__("" ::: "memory"); }
    initial = apic_read(APIC_OFFSET_TIMER_ICR);
    uint32_t count = initial / hz;
    if (count == 0) count = 1;
    apic_write(APIC_OFFSET_TIMER_ICR, count);
    apic_write(APIC_OFFSET_TIMER_LVT, APIC_TIMER_VECTOR | APIC_LVT_TIMER_MODE_PERIODIC);
}

void apic_init(void)
{
    struct cpu_info *cpu = cpu_info_get();

    if (cpu->has_x2apic) {
        uint64_t apic_base_msr = msr_read(APIC_BASE_MSR);
        if (!(apic_base_msr & (1ULL << 10))) {
            apic_base_msr |= (1ULL << 10);
            msr_write(APIC_BASE_MSR, apic_base_msr);
        }
    }

    if (!cpu->has_apic && !cpu->has_x2apic) {
        return;
    }

    apic_enable();

    apic_write(APIC_OFFSET_DFR, 0xFFFFFFFF);
    apic_write(APIC_OFFSET_LDR, (apic_read(APIC_OFFSET_LDR) & 0x00FFFFFF) | 1);
    apic_write(APIC_OFFSET_TPR, 0);

    apic_write(APIC_OFFSET_TIMER_DCR, APIC_DCR_DIV_1);
    apic_write(APIC_OFFSET_TIMER_LVT, APIC_LVT_MASKED | APIC_TIMER_VECTOR);

    apic_write(APIC_OFFSET_THERMAL_LVT, APIC_LVT_MASKED);
    apic_write(APIC_OFFSET_PERF_LVT, APIC_LVT_MASKED);
    apic_write(APIC_OFFSET_ERROR_LVT, APIC_LVT_MASKED);

    apic_write(APIC_OFFSET_SVR, APIC_SVR_ENABLE | APIC_SPURIOUS_VECTOR);
}

void apic_configure_pic_mode(void)
{
    /* PIC compatibility: 8259A PIC output is wired to LINT0 of the local APIC.
     * Configure LINT0 as ExtINT (delivery mode 0x7) and unmask it so PIC
     * interrupts (IRQ0/IRQ1/...) can reach the CPU. */
    apic_write(APIC_OFFSET_LINT0_LVT, 0x20 | (0x7u << 8));
    /* Keep LINT1 (typically NMI) masked */
    apic_write(APIC_OFFSET_LINT1_LVT, APIC_LVT_MASKED);
}

void apic_configure_ioapic_mode(void)
{
    /* IOAPIC mode: mask LINT0/LINT1, all device interrupts come via IOAPIC */
    apic_write(APIC_OFFSET_LINT0_LVT, APIC_LVT_MASKED);
    apic_write(APIC_OFFSET_LINT1_LVT, APIC_LVT_MASKED);
}

void ioapic_write(uint8_t reg, uint32_t value)
{
    g_ioapic_base[IOAPIC_REGSEL / 4] = reg;
    g_ioapic_base[IOAPIC_WINDOW / 4] = value;
}

uint32_t ioapic_read(uint8_t reg)
{
    g_ioapic_base[IOAPIC_REGSEL / 4] = reg;
    return g_ioapic_base[IOAPIC_WINDOW / 4];
}

void ioapic_init(void)
{
    g_ioapic_enabled = 1;

    uint32_t ver = ioapic_read(IOAPIC_VER);
    uint32_t max_redir = (ver >> 16) & 0xFF;
    (void)max_redir;

    for (int i = 0; i < 24; i++) {
        ioapic_set_irq(i, 0x20 + i, 1, 0);
    }
}

void ioapic_set_irq(uint8_t irq, uint8_t vector, int masked, uint32_t flags)
{
    uint64_t entry = vector;                                   /* bits 0-7: vector */
    entry |= (uint64_t)((flags & 0x3) << 13);                 /* bits 13-14: polarity */
    if (flags & (1 << 2)) entry |= (1ULL << 16);              /* bit 16: level-triggered */
    /* bit 11 = 0: physical destination mode (default) */
    if (masked) entry |= (1ULL << 17);                         /* bit 17: mask */

    uint8_t dest = apic_get_id();
    entry |= ((uint64_t)dest << 56);                           /* bits 56-63: destination APIC ID */

    ioapic_write(IOAPIC_REDTBL_BASE + irq * 2 + 0, (uint32_t)(entry & 0xFFFFFFFF));
    ioapic_write(IOAPIC_REDTBL_BASE + irq * 2 + 1, (uint32_t)((entry >> 32) & 0xFFFFFFFF));
}

void ioapic_set_override(uint8_t irq, uint8_t vector, int masked, uint32_t flags)
{
    ioapic_set_irq(irq, vector, masked, flags | (1 << 2));
}

#ifndef APIC_H
#define APIC_H

#include <stdint.h>
#include <stdbool.h>

#define APIC_BASE_MSR       0x1B
#define APIC_DEFAULT_PHYS   0xFEE00000u
#define APIC_OFFSET_ID      0x20
#define APIC_OFFSET_VER     0x30
#define APIC_OFFSET_TPR     0x80
#define APIC_OFFSET_APR     0x90
#define APIC_OFFSET_PPR     0xA0
#define APIC_OFFSET_EOI     0xB0
#define APIC_OFFSET_RRD     0xC0
#define APIC_OFFSET_LDR     0xD0
#define APIC_OFFSET_DFR     0xE0
#define APIC_OFFSET_SVR     0xF0
#define APIC_OFFSET_ISR     0x100
#define APIC_OFFSET_TMR     0x180
#define APIC_OFFSET_IRR     0x200
#define APIC_OFFSET_ESR     0x280
#define APIC_OFFSET_CMCI    0x2F0
#define APIC_OFFSET_ICR_LO  0x300
#define APIC_OFFSET_ICR_HI  0x310
#define APIC_OFFSET_TIMER_LVT  0x320
#define APIC_OFFSET_THERMAL_LVT 0x330
#define APIC_OFFSET_PERF_LVT   0x340
#define APIC_OFFSET_LINT0_LVT  0x350
#define APIC_OFFSET_LINT1_LVT  0x360
#define APIC_OFFSET_ERROR_LVT  0x370
#define APIC_OFFSET_TIMER_ICR  0x380
#define APIC_OFFSET_TIMER_DCR  0x3E0

#define APIC_SVR_ENABLE     (1u << 8)
#define APIC_SVR_FOCUS      (1u << 9)
#define APIC_LVT_MASKED     (1u << 16)
#define APIC_LVT_TIMER_MODE_PERIODIC (1u << 17)

/* APIC 定时器的中断向量。必须避开 0x20~0x27（PIC 的 IRQ0~7，
 * 0x20=PIT、0x21=键盘 等）以及 0x80（系统调用）/ 0x2C（鼠标），
 * 否则会和已有中断撞车。这里用 0x30。 */
#define APIC_TIMER_VECTOR   0x30

#define APIC_ICR_DSH_SELF    (1u << 18)
#define APIC_ICR_DSH_ALL     (2u << 18)
#define APIC_ICR_DSH_OTHER   (3u << 18)
#define APIC_ICR_LEVEL       (1u << 15)
#define APIC_ICR_ASSERT      (1u << 14)
#define APIC_ICR_TRIGMODE    (1u << 15)
#define APIC_ICR_INIT        (0x5u << 8)
#define APIC_ICR_STARTUP     (0x6u << 8)

#define APIC_DCR_DIV_1   0xB
#define APIC_DCR_DIV_2   0x0
#define APIC_DCR_DIV_4   0x1
#define APIC_DCR_DIV_8   0x2
#define APIC_DCR_DIV_16  0x3
#define APIC_DCR_DIV_32  0x8
#define APIC_DCR_DIV_64  0x9
#define APIC_DCR_DIV_128 0xA

#define APIC_SPURIOUS_VECTOR 0xFF

#define IOAPIC_DEFAULT_PHYS  0xFEC00000u
#define IOAPIC_REGSEL        0x00
#define IOAPIC_WINDOW        0x10

#define IOAPIC_IOREGSEL      0x00
#define IOAPIC_IOWIN         0x10
#define IOAPIC_VER           0x01
#define IOAPIC_ARB           0x02
#define IOAPIC_REDTBL_BASE   0x10

typedef void (*apic_isr_t)(void);

void apic_init(void);
/* Normalize an inherited enabled LAPIC for the kernel's 8259/PIT path.
 * Call after memory_init(), before user tasks, with interrupts disabled. */
void apic_prepare_pic_mode(void);
void apic_configure_pic_mode(void);
void apic_configure_ioapic_mode(void);
void apic_enable(void);
void apic_eoi(void);
uint32_t apic_read(uint32_t reg);
void apic_write(uint32_t reg, uint32_t value);
void apic_set_timer_freq(uint32_t hz);
void apic_set_timer_handler(apic_isr_t handler);

void ioapic_init(void);
void ioapic_set_irq(uint8_t irq, uint8_t vector, int masked, uint32_t flags);
void ioapic_set_override(uint8_t irq, uint8_t vector, int masked, uint32_t flags);

extern int g_ioapic_enabled;

uint8_t apic_get_id(void);
uint32_t apic_get_base(void);

#endif

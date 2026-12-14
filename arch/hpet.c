#include <stdint.h>
#include <stddef.h>
#include "string.h"
#include "hpet.h"
#include "acpi.h"
#include "memory.h"
#include "debug.h"

static volatile uint64_t *g_hpet_base;
static uint64_t g_hpet_freq;
static uint32_t g_hpet_num_timers;

static inline void hpet_write(uint32_t reg, uint64_t val)
{
    *(volatile uint64_t *)((uint8_t *)g_hpet_base + reg) = val;
}

static inline uint64_t hpet_read(uint32_t reg)
{
    return *(volatile uint64_t *)((uint8_t *)g_hpet_base + reg);
}

bool hpet_init(void)
{
    g_hpet_base = NULL;

    struct sdt_header *hpet_tbl = acpi_find_table(ACPI_HPET_SIG);
    if (!hpet_tbl) {
        return false;
    }

    struct {
        struct sdt_header hdr;
        uint32_t event_block_id;
        uint32_t base_lo;
        uint32_t base_hi;
        uint8_t hpet_number;
        uint16_t min_clock_tick;
        uint8_t page_prot;
    } __attribute__((packed)) *hpet = (void *)hpet_tbl;

    if (!hpet->base_lo) {
        return false;
    }

    g_hpet_base = (volatile uint64_t *)(uintptr_t)(hpet->base_lo & 0xFFFFFFF0ULL);
    g_hpet_num_timers = (uint32_t)((hpet_read(HPET_GCAP_ID) & HPET_GCAP_NUM_TIM) >> 8) + 1;

    uint64_t cap = hpet_read(HPET_GCAP_ID);
    g_hpet_freq = (cap >> 32) & 0xFFFFFFFFULL;

    if (g_hpet_freq == 0) {
        g_hpet_freq = 14318180ULL;
    }

    hpet_write(HPET_GEN_CONF, hpet_read(HPET_GEN_CONF) & ~HPET_GCAP_ENABLE_CNF);
    hpet_write(HPET_MAIN_CNT, 0);

    for (uint32_t i = 0; i < g_hpet_num_timers; i++) {
        uint32_t conf_reg = HPET_TIMER0_CONF + i * 0x20;
        hpet_write(conf_reg, 0);
    }

    hpet_write(HPET_GEN_CONF, hpet_read(HPET_GEN_CONF) | HPET_GCAP_ENABLE_CNF);

    return true;
}

uint64_t hpet_read_counter(void)
{
    if (!g_hpet_base) {
        return 0;
    }
    return hpet_read(HPET_MAIN_CNT);
}

void hpet_set_timer(uint32_t timer, uint64_t ticks, uint8_t vector, bool periodic)
{
    if (!g_hpet_base || timer >= g_hpet_num_timers) {
        return;
    }

    uint32_t conf_reg = HPET_TIMER0_CONF + timer * 0x20;
    uint32_t cmp_reg = HPET_TIMER0_CMP + timer * 0x20;

    uint64_t conf = HPET_TN_ENABLE | HPET_TN_64BIT;
    conf |= (uint64_t)vector << HPET_TN_INT_ROUTE_SHIFT;
    if (periodic) {
        conf |= HPET_TN_PERIODIC;
    }

    hpet_write(conf_reg, conf);
    hpet_write(cmp_reg, hpet_read(HPET_MAIN_CNT) + ticks);
}

void hpet_wait_ns(uint64_t ns)
{
    if (!g_hpet_base) {
        return;
    }
    uint64_t freq = g_hpet_freq;
    if (freq == 0) {
        return;
    }
    uint64_t start = hpet_read(HPET_MAIN_CNT);
    while ((hpet_read(HPET_MAIN_CNT) - start) < ns) {
        __asm__ __volatile__("" ::: "memory");
    }
}

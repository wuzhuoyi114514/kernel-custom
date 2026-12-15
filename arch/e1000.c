/* Single 82540EM, legacy descriptors, polled from the 100 Hz PIT. All DMA
 * objects live in supervisor-only, identity-mapped kernel BSS. */
#include "e1000.h"
#include "memory.h"
#include "pci.h"
#include "pit.h"

enum {
    CTRL = 0, STATUS = 8, IMC = 0xd8, RCTL = 0x100, TCTL = 0x400, TIPG = 0x410,
    RDBAL = 0x2800, RDBAH = 0x2804, RDLEN = 0x2808, RDH = 0x2810, RDT = 0x2818,
    TDBAL = 0x3800, TDBAH = 0x3804, TDLEN = 0x3808, TDH = 0x3810, TDT = 0x3818,
    RAL = 0x5400, RAH = 0x5404, RX_COUNT = 32, TX_COUNT = 16, BUF_SIZE = 2048
};
struct rx_desc {
    uint64_t buffer;
    uint16_t length, checksum;
    uint8_t status, errors;
    uint16_t special;
};
struct tx_desc {
    uint64_t buffer;
    uint16_t length;
    uint8_t cso, command, status, css;
    uint16_t special;
};
_Static_assert(sizeof(struct rx_desc) == 16 && sizeof(struct tx_desc) == 16, "legacy descriptors");
static volatile struct rx_desc rx[RX_COUNT] __attribute__((aligned(4096)));
static volatile struct tx_desc tx[TX_COUNT] __attribute__((aligned(4096)));
static uint8_t rx_data[RX_COUNT][BUF_SIZE] __attribute__((aligned(4096)));
static uint8_t tx_data[TX_COUNT][BUF_SIZE] __attribute__((aligned(4096)));
static volatile uint32_t *regs;
static unsigned head, tail;
static bool partial;

static uint32_t rd(unsigned r) { return regs[r / 4]; }
static void wr(unsigned r, uint32_t v) { regs[r / 4] = v; }
/* x86 coherent DMA and uncached MMIO. Keep buffer accesses on the correct
 * side of each descriptor ownership transfer. */
static void barrier(void) { __asm__ volatile("" ::: "memory"); }

bool e1000_init(uint8_t mac[6]) {
    pci_init();
    struct pci_device *dev = pci_find_device(0x8086, 0x100e);
    if (!dev || dev->class_code != PCI_CLASS_NETWORK) return false;
    uint32_t bar = dev->bar[0], base = bar & ~15u;
#ifdef AG_NATIVE64
    if ((bar & 7) || base < (64u << 20) || !paging_map_mmio64(base, 0x6000)) return false;
#else
    if ((bar & 7) || base < LINUX_LIMIT || (base & 0x1ffff)) return false;
    for (unsigned offset = 0; offset < 0x6000; offset += 4096) {
        uint32_t addr = base + offset;
        page_map(kernel_pd, addr, addr, PAGE_WRITE | PAGE_PCD | PAGE_PWT);
        if (page_get_phys(kernel_pd, addr) != addr) return false;
    }
    paging_switch_directory(kernel_pd);
#endif
    pci_enable_device(dev);
    regs = (volatile uint32_t *)(uintptr_t)base;
    if (rd(STATUS) == UINT32_MAX) return false;
    wr(IMC, UINT32_MAX);
    wr(RCTL, 0);
    wr(TCTL, 0);
    (void)rd(STATUS);
    if (!pit_delay_ms(10)) return false;
    wr(CTRL, rd(CTRL) | (1u << 26)); /* reset inherited firmware rings */
    if (!pit_delay_ms(10) || (rd(CTRL) & (1u << 26))) return false;
    wr(IMC, UINT32_MAX);
    uint32_t lo = rd(RAL), hi = rd(RAH);
    if ((!lo && !(hi & 0xffff)) || (lo & 1)) return false;
    memcpy(mac, &lo, 4);
    memcpy(mac + 4, &hi, 2);
    wr(RAH, (hi & 0xffff) | (1u << 31));
    wr(CTRL, rd(CTRL) | (1u << 6)); /* set link up */
    for (unsigned i = 0; i < RX_COUNT; i++) rx[i].buffer = (uint32_t)(uintptr_t)rx_data[i];
    for (unsigned i = 0; i < TX_COUNT; i++) {
        tx[i].buffer = (uint32_t)(uintptr_t)tx_data[i];
        tx[i].status = 1;
    }
    barrier();
    wr(RDBAL, (uint32_t)(uintptr_t)rx); wr(RDBAH, 0); wr(RDLEN, sizeof(rx));
    wr(RDH, 0); wr(RDT, RX_COUNT - 1);
    wr(TDBAL, (uint32_t)(uintptr_t)tx); wr(TDBAH, 0); wr(TDLEN, sizeof(tx));
    wr(TDH, 0); wr(TDT, 0);
    wr(TIPG, 10 | (8 << 10) | (6 << 20));
    wr(TCTL, 2 | 8 | (15 << 4) | (64 << 12)); /* EN, pad short packets, CT, COLD */
    wr(RCTL, 2 | (1u << 15) | (1u << 26));    /* EN, broadcast, strip CRC */
    return true;
}

bool e1000_link(void) { return (rd(STATUS) & 2) != 0; }

bool e1000_send(const uint8_t *packet, unsigned size) {
    if (size > 1514 || !(tx[tail].status & 1)) return false;
    barrier();
    memcpy(tx_data[tail], packet, size);
    tx[tail].length = size;
    tx[tail].command = 1 | 2 | 8; /* EOP, IFCS, RS */
    tx[tail].status = 0;
    barrier();
    tail = (tail + 1) % TX_COUNT;
    wr(TDT, tail);
    return true;
}

void e1000_poll(void (*receive)(const uint8_t *, unsigned)) {
    for (unsigned budget = 8; budget && (rx[head].status & 1); budget--) {
        barrier();
        bool last = rx[head].status & 2;
        unsigned n = rx[head].length;
        if (!partial && last && !rx[head].errors && n <= 1514) receive(rx_data[head], n);
        partial = !last;
        rx[head].status = 0;
        barrier();
        wr(RDT, head);
        head = (head + 1) % RX_COUNT;
    }
}

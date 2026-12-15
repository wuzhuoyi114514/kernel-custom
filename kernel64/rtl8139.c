/* RTL8139 legacy DMA mode. RCR.WRAP leaves the last frame contiguous in
 * the extra space at the end of the ring. Polling is serialized by net_tick. */
#include "kernel.h"
#include <pci.h>
#include <pit.h>
#include <e1000.h>

static uint16_t port;
static unsigned read_pos, tx;
static _Alignas(4096) uint8_t rxbuf[8192+16+2048], txbuf[4][2048];
bool rtl8139_init(uint8_t mac[6]) {
    struct pci_device *p = pci_find_device(0x10ec, 0x8139);
    if (!p || !(p->bar[0] & 1) || p->bar[0] > 65535 || p->bar[0] < 0x100) return false;
    pci_enable_device(p);
    port = p->bar[0] & ~3;
    outb(port + 0x52, 0);
    outb(port + 0x37, 0x10);
    for (unsigned i = 0; inb(port + 0x37) & 0x10; i++)
        if (i == 100 || !pit_delay_ms(1)) return false;
    for (int i = 0; i < 6; i++) mac[i] = inb(port + i);
    outw(port + 0x3c, 0);
    outl(port + 0x30, (uintptr_t)rxbuf);
    outb(port + 0x37, 0x0c);
    outl(port + 0x44, 0x78a); /* own MAC, broadcast, wrap, unlimited burst */
    outl(port + 0x40, 0x03000700);
    return true;
}
bool rtl8139_link(void) { return !(inb(port + 0x58) & 4); }
bool rtl8139_send(const uint8_t *data, unsigned n) {
    unsigned reg = port + 0x10 + tx*4;
    if (n > 1514 || n < 60 || !(inl(reg) & 0x2000)) return false;
    memcpy(txbuf[tx], data, n);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    outl(reg + 0x10, (uintptr_t)txbuf[tx]);
    outl(reg, n | (32 << 16));
    tx = (tx + 1) % 4;
    return true;
}
void rtl8139_poll(void (*receive)(const uint8_t *, unsigned)) {
    for (unsigned i = 0; i < 16 && !(inb(port + 0x37) & 1); i++) {
        volatile uint16_t *header = (void *)(rxbuf + read_pos);
        unsigned size = header[1];
        if (size == 0xfff0) break;
        if (size < 4 || size > 1518) {
            read_pos = inw(port + 0x3a) & 8191;
        } else {
            if (header[0] & 1) receive(rxbuf + read_pos + 4, size - 4);
            read_pos = (read_pos + size + 7) & 0x1ffc;
        }
        outw(port + 0x38, read_pos - 16);
    }
    outw(port + 0x3e, inw(port + 0x3e));
}

#include <stdint.h>

#define COM1 0x3F8
#define TX_RING_BYTES 8192u

static uint8_t tx_ring[TX_RING_BYTES];
static uint32_t tx_head, tx_tail;
static uint32_t tx_burst;
static int serial_available;

#ifdef SERIAL_HOST_TEST
extern void serial_test_outb(uint16_t port, uint8_t value);
extern uint8_t serial_test_inb(uint16_t port);
extern uint32_t serial_test_irq_save(void);
extern void serial_test_irq_restore(uint32_t flags);
#define outb serial_test_outb
#define inb serial_test_inb
#define irq_save serial_test_irq_save
#define irq_restore serial_test_irq_restore
#else
static inline void outb(uint16_t port, uint8_t value) {
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t value;
    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline uint32_t irq_save(void) {
    uint32_t flags;
    __asm__ __volatile__("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static inline void irq_restore(uint32_t flags) {
    __asm__ __volatile__("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}
#endif

void serial_init(void) {
    uint32_t flags = irq_save();
    serial_available = 0;
    tx_head = tx_tail = 0;
    tx_burst = 1;

    /* A missing UART must cost only the probe, never a per-byte timeout.
     * Two distinct scratch patterns also reject floating 0x00/0xFF ports. */
    uint8_t scratch = inb(COM1 + 7);
    outb(COM1 + 7, 0xA5);
    int present = inb(COM1 + 7) == 0xA5;
    outb(COM1 + 7, 0x5A);
    present = present && inb(COM1 + 7) == 0x5A;
    outb(COM1 + 7, scratch);
    if (present) {
        outb(COM1 + 1, 0);       /* Polled TX, UART interrupts disabled. */
        outb(COM1 + 3, 0x80);    /* Divisor latch access. */
        outb(COM1, 1);           /* 115200 baud. */
        outb(COM1 + 1, 0);
        outb(COM1 + 3, 0x03);    /* 8 data bits, no parity, one stop bit. */
        outb(COM1 + 4, 0x03);    /* DTR and RTS, without loopback/flow control. */
        outb(COM1 + 2, 0x07);    /* Enable FIFO and clear stale RX/TX. */
        uint8_t fifo = inb(COM1 + 2);
        if ((fifo & 0xC0u) == 0xC0u && fifo != 0xFF)
            tx_burst = 16;      /* A working 16550A-compatible FIFO. */
        else
            outb(COM1 + 2, 0);  /* 8250/16450 or broken early 16550 FIFO. */
        serial_available = 1;
    }
    irq_restore(flags);
}

/* Called with IRQs disabled. THRE means the holding register/FIFO is empty;
 * its known capacity bounds this write burst. A busy UART is never waited on. */
static void drain_tx(void) {
    if (!serial_available || tx_head == tx_tail) return;
    uint8_t status = inb(COM1 + 5);
    if (status == 0xFF || !(status & 0x20u)) return;
    for (uint32_t i = 0; i < tx_burst && tx_head != tx_tail; i++) {
        outb(COM1, tx_ring[tx_tail]);
        tx_tail = (tx_tail + 1u) & (TX_RING_BYTES - 1u);
    }
}

/* PIT service and writes each do bounded work. The software queue absorbs
 * bursts; if it fills, serial remains best effort and screen output proceeds. */
void serial_poll(void) {
    uint32_t flags = irq_save();
    drain_tx();
    irq_restore(flags);
}

void serial_panic_flush(void) {
    uint32_t flags = irq_save();
    for (unsigned i = 0; i < 100000 && tx_tail != tx_head; i++) drain_tx();
    irq_restore(flags);
}

void serial_putc(char c) {
    uint32_t flags = irq_save();
    if (serial_available) {
        uint32_t next = (tx_head + 1u) & (TX_RING_BYTES - 1u);
        if (next == tx_tail) {
            drain_tx();
            /* Preserve queued byte order; only the new byte can be dropped. */
            if (next != tx_tail) {
                tx_ring[tx_head] = (uint8_t)c;
                tx_head = next;
            }
        } else {
            tx_ring[tx_head] = (uint8_t)c;
            tx_head = next;
            drain_tx();
        }
    }
    irq_restore(flags);
}

void serial_puts(const char *text) {
    while (*text) serial_putc(*text++);
}

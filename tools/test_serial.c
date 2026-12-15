/* Deterministic 16550 TX model: real driver, no privileged instructions. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define SERIAL_HOST_TEST 1
#include "../arch/serial.c"

static uint8_t registers[8], fifo_kind;
static bool absent, ready, interrupts_enabled;
static unsigned reads, writes, status_reads, save_calls, restore_calls;
static unsigned capacity, burst_writes, transmitted;
static char output[3 * TX_RING_BYTES];

uint32_t serial_test_irq_save(void) {
    uint32_t flags = interrupts_enabled ? 0x200u : 0;
    interrupts_enabled = false;
    save_calls++;
    return flags;
}

void serial_test_irq_restore(uint32_t flags) {
    assert(!interrupts_enabled);
    interrupts_enabled = (flags & 0x200u) != 0;
    restore_calls++;
}

uint8_t serial_test_inb(uint16_t port) {
    assert(!interrupts_enabled && port >= COM1 && port <= COM1 + 7);
    reads++;
    if (absent) return 0xFF;
    unsigned index = port - COM1;
    if (index == 2) return registers[2] & 1u ? fifo_kind : 0;
    if (index == 5) {
        status_reads++;
        burst_writes = 0;
        return ready ? 0x60 : 0;
    }
    return registers[index];
}

void serial_test_outb(uint16_t port, uint8_t value) {
    assert(!interrupts_enabled && port >= COM1 && port <= COM1 + 7);
    writes++;
    if (absent) return;
    unsigned index = port - COM1;
    if (!index && !(registers[3] & 0x80u)) {
        assert(ready && ++burst_writes <= capacity);
        assert(transmitted < sizeof(output));
        output[transmitted++] = (char)value;
    } else {
        registers[index] = value;
    }
}

static void reset(bool missing, uint8_t fifo) {
    memset(registers, 0, sizeof(registers));
    memset(output, 0, sizeof(output));
    absent = missing;
    ready = true;
    interrupts_enabled = true;
    fifo_kind = fifo;
    capacity = fifo == 0xC0 ? 16 : 1;
    transmitted = burst_writes = reads = writes = status_reads = 0;
    save_calls = restore_calls = 0;
    serial_init();
    assert(interrupts_enabled && save_calls == restore_calls);
    if (!missing) {
        assert(registers[0] == 1 && registers[1] == 0 && registers[3] == 3);
        assert(registers[4] == 3 && tx_burst == capacity);
        assert((registers[2] & 1u) == (capacity == 16));
    }
}

static void test_absent(void) {
    reset(true, 0);
    unsigned before_reads = reads, before_writes = writes;
    serial_puts("No UART");
    serial_poll();
    assert(reads == before_reads && writes == before_writes && !transmitted);
    assert(save_calls == restore_calls && interrupts_enabled);
}

static void test_ready(uint8_t fifo) {
    reset(false, fifo);
    const char *text = "ready UART preserves the complete output in order\n";
    serial_puts(text);
    assert(transmitted == strlen(text) && !memcmp(output, text, transmitted));
    assert(tx_head == tx_tail && status_reads == transmitted);
    /* A caller that already disabled IRQs must not re-enable them. */
    interrupts_enabled = false;
    serial_putc('X');
    serial_poll();
    assert(!interrupts_enabled && save_calls == restore_calls);
}

static void test_busy_and_fifo(uint8_t fifo) {
    reset(false, fifo);
    ready = false;
    for (unsigned i = 0; i < 49; i++) serial_putc((char)i);
    assert(!transmitted && status_reads == 49);
    unsigned previous = status_reads;
    serial_poll();
    assert(status_reads == previous + 1 && !transmitted);
    ready = true;
    while (tx_head != tx_tail) {
        unsigned start = transmitted;
        serial_poll();
        assert(transmitted - start <= capacity && transmitted > start);
    }
    assert(transmitted == 49);
    for (unsigned i = 0; i < transmitted; i++) assert(output[i] == (char)i);
}

static void test_full_wrap_and_recovery(void) {
    reset(false, 0xC0);
    ready = false;
    for (unsigned i = 0; i < TX_RING_BYTES - 1u; i++) serial_putc((char)(i % 127));
    uint32_t head = tx_head;
    serial_puts("dropped");
    assert(!transmitted && head == tx_head);
    ready = true;
    serial_putc('Z');  /* A full queue drains once before preserving this byte. */
    assert(transmitted == 16);
    while (tx_head != tx_tail) serial_poll();
    assert(transmitted == TX_RING_BYTES && output[TX_RING_BYTES - 1u] == 'Z');
    for (unsigned i = 0; i < TX_RING_BYTES - 1u; i++) assert(output[i] == (char)(i % 127));

    /* Continue across another software-ring wrap without dropping ready TX. */
    for (unsigned i = 0; i < TX_RING_BYTES + 31u; i++) serial_putc((char)(i % 97));
    assert(transmitted == 2u * TX_RING_BYTES + 31u);
    for (unsigned i = 0; i < TX_RING_BYTES + 31u; i++)
        assert(output[TX_RING_BYTES + i] == (char)(i % 97));
    assert(save_calls == restore_calls && interrupts_enabled);
}

static void test_panic_flush(void) {
    reset(false, 0xC0);
    interrupts_enabled = ready = false;
    const char *msg = "PANIC PID 1 exited\r\nSystem halted\r\n";
    serial_puts(msg);
    unsigned before = status_reads;
    serial_panic_flush();
    assert(!transmitted && !interrupts_enabled && status_reads - before <= 100000);
    ready = true;
    serial_panic_flush();
    assert(!interrupts_enabled && transmitted == strlen(msg) && !memcmp(output, msg, transmitted));
}

int main(void) {
    test_absent();
    test_ready(0xC0);
    test_ready(0);
    test_ready(0x80); /* An early 16550's broken FIFO must stay disabled. */
    test_busy_and_fifo(0xC0);
    test_busy_and_fifo(0);
    test_full_wrap_and_recovery();
    test_panic_flush();
    puts("Serial nonblocking TX, FIFO, order, full-ring and IRQ tests passed");
    return 0;
}

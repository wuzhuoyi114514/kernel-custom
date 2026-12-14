#ifndef PIT_H
#define PIT_H

#include <stdbool.h>
#include "io.h"

/* Channel 2 one-shots also work while the scheduler IRQ is masked. */
static inline bool pit_delay_ms(uint32_t milliseconds)
{
    uint8_t speaker = inb(0x61);
    if (speaker == 0xFF) return false;
    while (milliseconds--) {
        outb(0x61, speaker & ~3u);
        outb(0x43, 0xB0); /* channel 2, binary mode 0, lo/hi count */
        outb(0x42, 1194u & 0xFFu);
        outb(0x42, 1194u >> 8);
        outb(0x61, (speaker & ~3u) | 1u);
        uint32_t guard = 1000000;
        while (!(inb(0x61) & 0x20u) && --guard) {
            __asm__ volatile ("pause" ::: "memory");
        }
        if (!guard) {
            outb(0x61, speaker);
            return false;
        }
    }
    outb(0x61, speaker);
    return true;
}

#endif

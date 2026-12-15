#ifndef KEYBOARD_H
#define KEYBOARD_H

#include <stdint.h>

void keyboard_init(void);
int keyboard_request_reset(void);
/* The i8042 path may be a physical PS/2 device or firmware compatibility
 * input. Neither initialization nor received bytes identify a device count. */
struct keyboard_status {
    uint32_t ps2_initialized;
    /* Lifetime scan-byte counters include prefixes and key releases. */
    uint32_t ps2_scancodes;
    uint32_t usb_scancodes;
};
void keyboard_get_status(struct keyboard_status *status);
int keyboard_pending(void);
char keyboard_buffer_pop(void);
int keyboard_take_interrupt(void);
int  keyboard_buffer_push(char c);
/* HID keyboard LED usage order: bit 0 Num, bit 1 Caps, bit 2 Scroll Lock. */
uint8_t keyboard_get_leds(void);

#endif

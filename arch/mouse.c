#include "mouse.h"
#include "io.h"
#include "debug.h"
#include "usb.h"
#ifdef AG_NATIVE64
#include <input64.h>
#endif

static struct {
    uint8_t packet[3];
    int stage;
    struct mouse_event events[MOUSE_BUF_SIZE];
    int head, tail;
    int initialized;
} mouse;

static int mouse_wait(uint8_t mask, uint8_t value) {
    for (uint32_t i = 0; i < 100000; i++) {
        uint8_t status = inb(0x64);
        if (status == 0xFF) return 0;
        if ((status & mask) == value) return 1;
        __asm__ __volatile__("pause");
    }
    return 0;
}

static int mouse_command(uint8_t cmd) {
    if (!mouse_wait(2, 0)) return 0;
    outb(0x64, 0xD4);
    if (!mouse_wait(2, 0)) return 0;
    outb(0x60, cmd);
    if (!mouse_wait(1, 1)) return 0;
    return inb(0x60) == 0xFA;
}

#ifdef AG_NATIVE64
void mouse_reset_console(void) { mouse.tail = mouse.head; }
#endif

static void mouse_push_event(int dx, int dy, int wheel, uint8_t buttons, int usb) {
#ifdef AG_NATIVE64
    if (input_mouse(dx, dy, wheel, buttons, usb)) return;
#else
    (void)usb;
#endif
    int next = (mouse.head + 1) % MOUSE_BUF_SIZE;
    if (next != mouse.tail) {
        mouse.events[mouse.head].dx = dx;
        mouse.events[mouse.head].dy = dy;
        mouse.events[mouse.head].buttons = buttons;
        mouse.events[mouse.head].wheel = wheel < -127 ? -127 : wheel > 127 ? 127 : wheel;
        mouse.head = next;
    }
}

void mouse_init(void) {
    mouse.stage = 0;
    mouse.head = mouse.tail = 0;
    mouse.initialized = 0;

    if (!mouse_wait(2, 0)) goto absent;
    for (uint32_t i = 0; i < 256 && (inb(0x64) & 1); i++) inb(0x60);
    outb(0x64, 0xA8);
    if (!mouse_wait(2, 0)) goto absent;
    outb(0x64, 0x20);
    if (!mouse_wait(1, 1)) goto absent;
    uint8_t config = inb(0x60);
    if (!mouse_wait(2, 0)) goto absent;
    outb(0x64, 0x60);
    if (!mouse_wait(2, 0)) goto absent;
    outb(0x60, (config | 3u) & ~0x20u);

    if (!mouse_command(0xF6) || !mouse_command(0xE8) ||
        !mouse_command(2) || !mouse_command(0xF4)) goto absent;
    mouse.initialized = 1;
    dbg_msg("mouse", "initialized");
    return;
absent:
    dbg_msg("mouse", "PS/2 unavailable, continuing boot");
}

int mouse_event_pop(struct mouse_event *ev) {
    usb_poll();
    if (mouse.head == mouse.tail)
        return -1;
    *ev = mouse.events[mouse.tail];
    mouse.tail = (mouse.tail + 1) % MOUSE_BUF_SIZE;
    return 0;
}

/* Allow USB HID devices to inject mouse deltas into the same event queue. */
void mouse_feed_event(int dx, int dy, uint8_t buttons) {
    mouse_push_event(dx, dy, 0, buttons, 1);
}

void mouse_feed_event_ex(int dx, int dy, int wheel, uint8_t buttons) {
    mouse_push_event(dx, dy, wheel, buttons, 1);
}

void mouse_handler(void) {
    uint8_t status = inb(0x64);
    if ((status & 0x21) != 0x21) return;
    uint8_t data = inb(0x60);

    if (status & 0xC0) { /* parity error or receive timeout */
        mouse.stage = 0;
        return;
    }

    if (!mouse.initialized) return;

    if (mouse.stage == 0) {
        if (!(data & 0x08)) return;
        mouse.packet[0] = data;
        mouse.stage = 1;
    } else if (mouse.stage == 1) {
        mouse.packet[1] = data;
        mouse.stage = 2;
    } else {
        mouse.packet[2] = data;
        mouse.stage = 0;

        /* PS/2 movement is signed nine-bit, with each sign in byte 0.
         * USB HID's int8_t encoding cannot be used for these two bytes. */
        int dx = (int)mouse.packet[1] - ((mouse.packet[0] & 0x10u) ? 256 : 0);
        int dy = -((int)mouse.packet[2] - ((mouse.packet[0] & 0x20u) ? 256 : 0));
        uint8_t btns = mouse.packet[0] & 0x07;
        /* Overflow makes displacement unusable; still deliver button changes. */
        if (mouse.packet[0] & 0xC0) dx = dy = 0;

        mouse_push_event(dx, dy, 0, btns, 0);
    }
}

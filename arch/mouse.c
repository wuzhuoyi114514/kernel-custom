#include "mouse.h"
#include "io.h"
#include "debug.h"

static struct {
    uint8_t packet[3];
    int stage;
    struct mouse_event events[MOUSE_BUF_SIZE];
    int head, tail;
    int initialized;
} mouse;

static inline void mouse_wait_write(void) {
    while (inb(0x64) & 0x02);
}

static inline void mouse_wait_read(void) {
    while (!(inb(0x64) & 0x01));
}

static inline uint8_t mouse_read_data(void) {
    mouse_wait_read();
    return inb(0x60);
}

static void mouse_write_cmd(uint8_t cmd) {
    mouse_wait_write();
    outb(0x64, 0xD4);
    mouse_wait_write();
    outb(0x60, cmd);
}

static uint8_t mouse_read_ack(void) {
    return mouse_read_data();
}

static void mouse_push_event(int dx, int dy, uint8_t buttons) {
    int next = (mouse.head + 1) % MOUSE_BUF_SIZE;
    if (next != mouse.tail) {
        mouse.events[mouse.head].dx = dx;
        mouse.events[mouse.head].dy = dy;
        mouse.events[mouse.head].buttons = buttons;
        mouse.head = next;
    }
}

static void mouse_flush(void) {
    while (inb(0x64) & 0x01) inb(0x60);
}

void mouse_init(void) {
    mouse.stage = 0;
    mouse.head = mouse.tail = 0;
    mouse.initialized = 0;

    mouse_flush();

    mouse_wait_write();
    outb(0x64, 0xA8);

    mouse_wait_write();
    outb(0x64, 0x20);
    uint8_t status = mouse_read_data();
    status |= 0x02;
    status |= 0x01;
    mouse_wait_write();
    outb(0x64, 0x60);
    mouse_wait_write();
    outb(0x60, status);

    mouse_write_cmd(0xF6);
    if (mouse_read_ack() != 0xFA) {
        dbg_msg("mouse", "set defaults failed");
        return;
    }

    mouse_write_cmd(0xE8);
    if (mouse_read_ack() != 0xFA) return;
    mouse_wait_write();
    outb(0x60, 2);
    if (mouse_read_data() != 0xFA) return;

    mouse_write_cmd(0xF4);
    if (mouse_read_ack() != 0xFA) {
        dbg_msg("mouse", "enable failed");
        return;
    }

    mouse.initialized = 1;
    dbg_msg("mouse", "initialized");
}

int mouse_event_pop(struct mouse_event *ev) {
    if (mouse.head == mouse.tail)
        return -1;
    *ev = mouse.events[mouse.tail];
    mouse.tail = (mouse.tail + 1) % MOUSE_BUF_SIZE;
    return 0;
}

void mouse_handler(void) {
    uint8_t status = inb(0x64);
    if (!(status & 0x20)) return;
    uint8_t data = inb(0x60);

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

        int dx = (int)(int8_t)mouse.packet[1];
        int dy = -(int)(int8_t)mouse.packet[2];
        uint8_t btns = mouse.packet[0] & 0x07;

        mouse_push_event(dx, dy, btns);
    }
}

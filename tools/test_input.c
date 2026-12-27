/* Exercise the production Set-1 decoder and PS/2 packet path with a mocked
 * i8042. Run tools/test_input.py for host ASan/UBSan checks. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "keyboard.h"
#include "mouse.h"
#include "usb.h"

void keyboard_handler(void);
void mouse_handler(void);

static struct {
    uint8_t data, status;
} pending[16];
static unsigned input_head, input_tail, data_reads;
static uint8_t controller_config;
static int write_config, to_mouse, absent;

static void queue_byte(uint8_t data, uint8_t status) {
    assert(input_head - input_tail < 16);
    pending[input_head % 16].data = data;
    pending[input_head++ % 16].status = status | 1;
}

uint8_t inb(uint16_t port) {
    if (absent) return 0xFF;
    if (port == 0x64)
        return input_head == input_tail ? 0 : pending[input_tail % 16].status;
    assert(port == 0x60 && input_head != input_tail);
    data_reads++;
    return pending[input_tail++ % 16].data;
}

void outb(uint16_t port, uint8_t data) {
    assert(!absent);
    if (port == 0x64) {
        if (data == 0x20) queue_byte(controller_config, 0);
        else if (data == 0x60) write_config = 1;
        else if (data == 0xD4) to_mouse = 1;
        else assert(data == 0xAE || data == 0xA8);
    } else {
        assert(port == 0x60);
        if (write_config) {
            controller_config = data;
            write_config = 0;
        } else {
            queue_byte(0xFA, to_mouse ? 0x20 : 0);
            to_mouse = 0;
        }
    }
}

void usb_poll(void) {}

static void key(uint8_t code) {
    keyboard_feed_scancode(code);
}

static void tap(uint8_t code) {
    key(code);
    key(code | 0x80u);
}

static void expect_char(char expected) {
    assert(keyboard_buffer_pop() == expected);
    assert(!keyboard_buffer_pop());
}

static void irq_key(uint8_t code, uint8_t errors) {
    queue_byte(code, errors);
    keyboard_handler();
    assert(input_head == input_tail);
}

static void test_initialization(void) {
    struct keyboard_status status;
    keyboard_get_status(NULL);
    absent = 1;
    keyboard_init();
    keyboard_get_status(&status);
    assert(!status.ps2_initialized && !status.ps2_scancodes && !status.usb_scancodes);
    mouse_init();
    absent = 0;
    controller_config = 0x30;
    keyboard_init();
    keyboard_get_status(&status);
    assert(status.ps2_initialized && !status.ps2_scancodes && !status.usb_scancodes);
    assert((controller_config & 0x51) == 0x41);
    mouse_init();
    assert((controller_config & 0x63) == 0x43);
    assert(input_head == input_tail);
}

static void test_keyboard_diagnostics(void) {
    struct keyboard_status status;
    keyboard_get_status(&status);
    uint32_t before = status.ps2_scancodes;
    uint32_t usb_before = status.usb_scancodes;
    unsigned reads = data_reads;
    keyboard_handler(); /* Empty IRQ: no byte was received. */
    absent = 1;
    keyboard_handler(); /* An absent i8042 returns an invalid 0xFF status. */
    absent = 0;
    assert(data_reads == reads);

    tap(0x1E); expect_char('a'); /* USB injection is a separate input source. */
    irq_key(0x1E, 0x80); /* Bad parity. */
    irq_key(0x1E, 0x40); /* Receive timeout. */
    queue_byte(0x08, 0x20);
    reads = data_reads;
    keyboard_handler(); /* AUX data belongs to the mouse. */
    assert(data_reads == reads);
    mouse_handler();
    keyboard_get_status(&status);
    assert(status.ps2_initialized && status.ps2_scancodes == before);
    assert(status.usb_scancodes == usb_before + 2);
    assert(!keyboard_buffer_pop());
    mouse_init(); /* Discard the partial mouse packet. */

    irq_key(0x1E, 0); irq_key(0x9E, 0); expect_char('a');
    irq_key(0xE0, 0); irq_key(0x48, 0); expect_char(0x11);
    irq_key(0xE0, 0); irq_key(0xC8, 0);
    keyboard_get_status(&status);
    assert(status.ps2_initialized && status.ps2_scancodes == before + 6);
    assert(status.usb_scancodes == usb_before + 2);

    absent = 1;
    keyboard_init(); /* Failed reinitialization clears readiness, not history. */
    absent = 0;
    keyboard_get_status(&status);
    assert(!status.ps2_initialized && status.ps2_scancodes == before + 6);
    assert(status.usb_scancodes == usb_before + 2);
    keyboard_init();
    keyboard_get_status(&status);
    assert(status.ps2_initialized && status.ps2_scancodes == before + 6);
    assert(status.usb_scancodes == usb_before + 2);
}

static void test_locks_and_keypad(void) {
    assert(keyboard_get_leds() == 1);
    tap(0x48); expect_char('8');
    tap(0x1E); expect_char('a');

    key(0x3A); key(0x3A); key(0x3A); /* typematic cannot toggle the lock */
    assert(keyboard_get_leds() == 3);
    key(0xBA);
    tap(0x1E); expect_char('A');
    key(0x2A); tap(0x1E); expect_char('a');
    tap(0x02); expect_char('!');
    key(0xAA);
    key(0x1D); tap(0x1E); expect_char(1); key(0x9D);
    tap(0x3A);
    assert(keyboard_get_leds() == 1);

    tap(0x45);
    assert(!keyboard_get_leds());
    tap(0x48); expect_char(0x11);
    tap(0x4B); expect_char(0x13);
    tap(0x50); expect_char(0x12);
    tap(0x4D); expect_char(0x14);
    key(0x2A); tap(0x48); expect_char('8'); key(0xAA);
    tap(0x4A); expect_char('-');
    tap(0x4E); expect_char('+');
    key(0xE0); key(0x1C); key(0xE0); key(0x9C); expect_char('\n');
    key(0xE0); key(0x35); key(0xE0); key(0xB5); expect_char('/');

    tap(0x46);
    assert(keyboard_get_leds() == 4);
    tap(0x46); tap(0x45);
    assert(keyboard_get_leds() == 1);
    const uint8_t pause[] = {0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5};
    for (unsigned i = 0; i < sizeof(pause); i++) key(pause[i]);
    assert(keyboard_get_leds() == 1 && !keyboard_buffer_pop());
    tap(0x1E); expect_char('a');
}

static void test_keyboard_irq_isolation(void) {
    /* USB's E0 prefix must survive a PS/2 key in between its two bytes. */
    key(0xE0);
    irq_key(0x1E, 0); irq_key(0x9E, 0);
    expect_char('a');
    key(0x48); expect_char(0x11);
    key(0xE0); key(0xC8);

    /* The independent PS/2 prefix must likewise survive USB input. */
    irq_key(0xE0, 0);
    tap(0x30); expect_char('b');
    irq_key(0x50, 0); expect_char(0x12);
    irq_key(0xE0, 0); irq_key(0xD0, 0);

    irq_key(0xE0, 0);
    irq_key(0x48, 0x80); /* Bad parity drops the byte and clears the prefix. */
    irq_key(0x48, 0); irq_key(0xC8, 0); expect_char('8');
    irq_key(0x1E, 0x40); /* Receive timeout cannot produce a character. */
    assert(!keyboard_buffer_pop());

    unsigned before = data_reads;
    queue_byte(0x08, 0x20);
    keyboard_handler();
    assert(data_reads == before); /* IRQ1 cannot steal an AUX byte. */
    mouse_handler();
    assert(input_head == input_tail);
    mouse_init();
}

static void mouse_byte(uint8_t data, uint8_t errors) {
    queue_byte(data, 0x20 | errors);
    mouse_handler();
    assert(input_head == input_tail);
}

static void packet(uint8_t header, uint8_t x, uint8_t y) {
    mouse_byte(header, 0); mouse_byte(x, 0); mouse_byte(y, 0);
}

static void expect_mouse(int x, int y, uint8_t buttons) {
    struct mouse_event event;
    assert(mouse_event_pop(&event) == 0);
    assert(event.dx == x && event.dy == y && event.buttons == buttons && !event.wheel);
    assert(mouse_event_pop(&event) == -1);
}

static void test_ps2_mouse_packets(void) {
    packet(0x08, 200, 200); expect_mouse(200, -200, 0);
    packet(0x39, 56, 56); expect_mouse(-200, 200, 1);
    packet(0x0A, 255, 255); expect_mouse(255, -255, 2);
    packet(0x38, 1, 1); expect_mouse(-255, 255, 0);
    packet(0x0B, 1, 1); expect_mouse(1, -1, 3);
    packet(0xC8, 200, 200); expect_mouse(0, 0, 0); /* Release despite overflow. */

    mouse_byte(0x08, 0);
    mouse_byte(2, 0x80); /* Drop a damaged partial packet and resynchronize. */
    packet(0x08, 3, 4); expect_mouse(3, -4, 0);
    mouse_byte(0x08, 0);
    mouse_byte(2, 0x40);
    packet(0x08, 5, 6); expect_mouse(5, -6, 0);
    mouse_byte(0, 0); /* A first byte without the synchronization bit is ignored. */
    packet(0x08, 7, 8); expect_mouse(7, -8, 0);

    unsigned before = data_reads;
    queue_byte(0x1E, 0);
    mouse_handler();
    assert(data_reads == before); /* IRQ12 cannot steal a keyboard byte. */
    keyboard_handler(); expect_char('a');
    mouse_handler(); /* No output-buffer-full bit: do not read data. */
    assert(input_head == input_tail);
}

#ifdef AG_NATIVE64
#include "input64.h"
#include <linux/input-event-codes.h>
uint64_t ticks;

static void expect_event(unsigned type, unsigned code, int value) {
    struct aka_input_frame frame;
    assert(input_pending());
    input_pop(&frame);
    assert(frame.count == 2 && frame.events[0].type == type);
    assert(frame.events[0].code == code && frame.events[0].value == value);
    assert(frame.events[1].type == EV_SYN && frame.events[1].code == SYN_REPORT);
}

static void test_grab(void) {
    irq_key(0x9e, 0); /* release the last key in test_ps2_mouse_packets */
    key(0x2a);
    input_grab(true);
    key(0xaa);
    irq_key(0xe0, 0); irq_key(0x5b, 0);
    key(0xe0); key(0x5b);
    irq_key(0xe0, 0); irq_key(0xdb, 0);
    key(0x1e); key(0x1e); key(0x9e);
    key(0xe0); key(0xdb);
    expect_event(EV_KEY, KEY_LEFTMETA, 1);
    expect_event(EV_KEY, KEY_A, 1);
    expect_event(EV_KEY, KEY_A, 2);
    expect_event(EV_KEY, KEY_A, 0);
    expect_event(EV_KEY, KEY_LEFTMETA, 0);
    packet(0x09, 0, 0);
    packet(0x08, 0, 0);
    expect_event(EV_KEY, BTN_LEFT, 1);
    expect_event(EV_KEY, BTN_LEFT, 0);
    struct mouse_event event;
    assert(!input_pending() && !keyboard_buffer_pop() && mouse_event_pop(&event) == -1);

    key(0x1d);
    for (int i = 0; i < 256; i++) mouse_feed_event(1, 0, 0);
    expect_event(EV_SYN, SYN_DROPPED, 0);
    expect_event(EV_KEY, KEY_LEFTCTRL, 1);
    assert(!input_pending());
    key(0x1e);
    input_grab(false);
    key(0x1e); key(0x9e); key(0x9d);
    assert(!input_pending() && !keyboard_buffer_pop());
    tap(0x1e); expect_char('a');
    puts("Native exclusive input, overflow recovery and console restore passed");
}
#endif

int main(void) {
    test_initialization();
    test_keyboard_diagnostics();
    test_locks_and_keypad();
    test_keyboard_irq_isolation();
    test_ps2_mouse_packets();
#ifdef AG_NATIVE64
    test_grab();
#else
    puts("Keyboard and PS/2 mouse tests passed");
#endif
    return 0;
}

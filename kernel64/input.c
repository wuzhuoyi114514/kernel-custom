#include "kernel.h"
#include <input64.h>

enum { EV_SYN = 0, EV_KEY = 1, EV_REL = 2, SYN_REPORT = 0, SYN_DROPPED = 3,
       REL_X = 0, REL_Y = 1, REL_WHEEL = 8, BTN_LEFT = 272 };

/* Standard Set 1 makes through KP_DOT and 86..88 already match evdev.
 * Ignore fake shifts in E0 Print Screen/navigation sequences. */
static const uint8_t e0_codes[128] = {
    [0x1c] = 96, [0x1d] = 97, [0x35] = 98, [0x37] = 99, [0x38] = 100,
    [0x47] = 102, [0x48] = 103, [0x49] = 104, [0x4b] = 105, [0x4d] = 106,
    [0x4f] = 107, [0x50] = 108, [0x51] = 109, [0x52] = 110, [0x53] = 111,
    [0x5b] = 125, [0x5c] = 126, [0x5d] = 127, /* Left Meta, Right Meta, Compose */
};

static struct aka_input_frame queue[256];
static unsigned head, count;
static bool grabbed;
static uint8_t owners[128], buttons[2];
/* Keys held over a focus change must break before typing in the new session. */
static bool suppressed[128];
static uint8_t suppressed_buttons;

void input_grab(bool active) {
    grabbed = active;
    head = count = 0;
    for (unsigned i = 0; i < COUNT(owners); i++) suppressed[i] = owners[i] != 0;
    suppressed_buttons = buttons[0] | buttons[1];
    keyboard_reset_console();
    mouse_reset_console();
}

static void append(struct aka_input_frame *f, unsigned type, unsigned code, int value) {
    f->events[f->count++] = (struct aka_input_event){type, code, value};
}

static void push(struct aka_input_frame *f) {
    f->time_ms = ticks * (1000 / HZ);
    append(f, EV_SYN, SYN_REPORT, 0);
    queue[(head + count++) % COUNT(queue)] = *f;
}

static void submit(struct aka_input_frame *f) {
    if (!f->count) return;
    if (count < COUNT(queue)) {
        push(f);
        return;
    }
    /* Never lose just a release. Reset the consumer and replay current
     * state, one key per frame, with modifiers before ordinary keys. */
    head = count = 0;
    struct aka_input_frame reset = {0};
    append(&reset, EV_SYN, SYN_DROPPED, 0);
    for (unsigned i = 0; i < 8; i++)
        if ((buttons[0] | buttons[1]) & ~suppressed_buttons & (1u << i))
            append(&reset, EV_KEY, BTN_LEFT + i, 1);
    push(&reset);
    for (int phase = 0; phase < 2; phase++) {
        for (unsigned i = 1; i < COUNT(owners); i++) {
            bool modifier = i == 29 || i == 42 || i == 54 || i == 56 ||
                            i == 97 || i == 100 || i == 125 || i == 126;
            if (modifier == phase || !owners[i] || suppressed[i]) continue;
            struct aka_input_frame held = {0};
            append(&held, EV_KEY, i, 1);
            push(&held);
        }
    }
}

bool input_key(uint8_t scan, bool extended, bool usb) {
    unsigned code = scan & 0x7f;
    if (extended) code = e0_codes[code];
    else if (code > 83 && (code < 86 || code > 88)) code = 0;
    if (!code) return grabbed;
    uint8_t before = owners[code], source = usb ? 2 : 1;
    bool release = scan & 0x80;
    if (release) owners[code] &= ~source;
    else owners[code] |= source;
    if (suppressed[code]) {
        if (!owners[code]) suppressed[code] = false;
        return true;
    }
    if (!grabbed) return false;
    if (release ? (!before || owners[code]) : (before && !(before & source))) return true;
    struct aka_input_frame f = {0};
    append(&f, EV_KEY, code, release ? 0 : before ? 2 : 1);
    submit(&f);
    return true;
}

bool input_mouse(int dx, int dy, int wheel, uint8_t mask, bool usb) {
    uint8_t before = (buttons[0] | buttons[1]) & ~suppressed_buttons;
    buttons[usb] = mask;
    uint8_t after = buttons[0] | buttons[1];
    suppressed_buttons &= after;
    after &= ~suppressed_buttons;
    if (!grabbed) return false;
    struct aka_input_frame f = {0};
    if (dx) append(&f, EV_REL, REL_X, dx);
    if (dy) append(&f, EV_REL, REL_Y, dy);
    if (wheel) append(&f, EV_REL, REL_WHEEL, wheel);
    for (unsigned i = 0; i < 8; i++)
        if ((before ^ after) & (1u << i)) append(&f, EV_KEY, BTN_LEFT + i, (after >> i) & 1);
    submit(&f);
    return true;
}

bool input_pending(void) { return count != 0; }

void input_pop(struct aka_input_frame *frame) {
    *frame = queue[head];
    head = (head + 1) % COUNT(queue);
    count--;
}

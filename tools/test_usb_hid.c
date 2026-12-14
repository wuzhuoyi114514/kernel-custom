/* Host checks for the production HID parser and input-state handling.
 * tools/test_usb_hid.py supplies host headers and enables ASan/UBSan. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "usb_hid.h"

static uint8_t scancodes[4096];
static unsigned scancode_count;
static int mouse_x, mouse_y, mouse_wheel;
static uint8_t mouse_buttons;
static unsigned mouse_event_count;

void keyboard_feed_scancode(uint8_t scancode) {
    assert(scancode_count < sizeof(scancodes));
    scancodes[scancode_count++] = scancode;
}

void mouse_feed_event_ex(int x, int y, int wheel, uint8_t buttons) {
    mouse_x = x;
    mouse_y = y;
    mouse_wheel = wheel;
    mouse_buttons = buttons;
    mouse_event_count++;
}

static const uint8_t keyboard_descriptor[] = {
    0x05, 1, 0x09, 6, 0xA1, 1,                         /* Keyboard collection */
    0x05, 7, 0x19, 0xE0, 0x29, 0xE7,                  /* Eight modifiers */
    0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2,
    0x95, 1, 0x75, 8, 0x81, 1,                        /* Reserved byte */
    0x95, 6, 0x75, 8, 0x15, 0, 0x25, 0x65,            /* Six key array */
    0x05, 7, 0x19, 0, 0x29, 0x65, 0x81, 0, 0xC0,
};

static const uint8_t mouse_descriptor[] = {
    0x05, 1, 0x09, 2, 0xA1, 1, 0x09, 1, 0xA1, 0,     /* Mouse/pointer */
    0x05, 9, 0x19, 1, 0x29, 3, 0x15, 0, 0x25, 1,     /* Three buttons */
    0x95, 3, 0x75, 1, 0x81, 2,
    0x95, 1, 0x75, 5, 0x81, 1,                        /* Padding */
    0x05, 1, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38,      /* X, Y, wheel */
    0x15, 0x81, 0x25, 0x7F, 0x75, 8, 0x95, 3, 0x81, 6,
    0xC0, 0xC0,
};

static const uint8_t nkro_descriptor[] = {
    0x05, 1, 0x09, 6, 0xA1, 1, 0x85, 7,               /* Keyboard, report 7 */
    0x05, 7, 0x19, 0, 0x29, 0xE7,                     /* Usage bitmap */
    0x15, 0, 0x25, 1, 0x75, 1, 0x95, 0xE8, 0x81, 2, 0xC0,
};

static const uint8_t wide_mouse_descriptor[] = {
    0x05, 1, 0x09, 2, 0xA1, 1, 0x85, 3,               /* Mouse, report 3 */
    0x09, 0x30, 0x09, 0x31,                           /* Signed 16-bit X/Y */
    0x16, 0, 0x80, 0x26, 0xFF, 0x7F,
    0x75, 16, 0x95, 2, 0x81, 6, 0xC0,
};

static void test_keyboard_repeat_and_ownership(void) {
    struct usb_hid_state first, second;
    usb_hid_init(&first, 1);
    assert(usb_hid_parse_descriptor(&first, keyboard_descriptor,
                                    sizeof(keyboard_descriptor)));
    assert(first.report_bytes == 8 && first.has_keyboard && !first.has_mouse);

    unsigned start = scancode_count;
    uint8_t report[8] = {2, 0, 4};                     /* Left Shift + A */
    usb_hid_report(&first, report, sizeof(report));
    assert(scancode_count == start + 2);
    assert(scancodes[start] == 0x2A && scancodes[start + 1] == 0x1E);
    usb_hid_report(&first, report, sizeof(report));
    assert(scancode_count == start + 2);               /* No duplicate makes */
    usb_hid_tick(&first, 499);
    assert(scancode_count == start + 2);
    usb_hid_tick(&first, 1);
    assert(scancode_count == start + 3 && scancodes[start + 2] == 0x1E);

    report[2] = 1;                                    /* ErrorRollOver */
    usb_hid_report(&first, report, sizeof(report));
    assert(scancode_count == start + 3);               /* Keep held keys */
    usb_hid_init(&second, 1);
    report[2] = 4;
    usb_hid_report(&second, report, sizeof(report));
    assert(scancode_count == start + 3);
    usb_hid_release(&first);
    assert(scancode_count == start + 3);               /* Second still holds */
    usb_hid_release(&second);
    assert(scancode_count == start + 5);
}

static void test_mouse_and_ownership(void) {
    struct usb_hid_state first, second;
    usb_hid_init(&first, 2);
    assert(usb_hid_parse_descriptor(&first, mouse_descriptor,
                                    sizeof(mouse_descriptor)));
    assert(first.report_bytes == 4 && first.has_mouse);

    unsigned start = mouse_event_count;
    const uint8_t report[] = {5, 0xFB, 7, 0xFF};       /* L+M, -5/+7, wheel -1 */
    usb_hid_report(&first, report, sizeof(report));
    assert(mouse_event_count == start + 1);
    assert(mouse_x == -5 && mouse_y == 7 && mouse_wheel == -1 && mouse_buttons == 5);

    usb_hid_init(&second, 2);
    const uint8_t boot_report[] = {1, 0, 0};           /* Second holds left */
    usb_hid_report(&second, boot_report, sizeof(boot_report));
    assert(mouse_buttons == 5);
    usb_hid_release(&first);
    assert(mouse_buttons == 1);
    usb_hid_release(&second);
    assert(mouse_buttons == 0);
}

static void test_nkro_and_wide_axes(void) {
    struct usb_hid_state state;
    usb_hid_init(&state, 0);
    assert(usb_hid_parse_descriptor(&state, nkro_descriptor, sizeof(nkro_descriptor)));
    assert(state.report_bytes == 30 && state.has_ids);
    uint8_t report[30] = {7};
    report[1] = 1u << 4;                              /* Usage A */
    report[29] = 2;                                   /* Left Shift */
    unsigned start = scancode_count;
    usb_hid_report(&state, report, sizeof(report));
    assert(scancode_count == start + 2);
    assert(scancodes[start] == 0x2A && scancodes[start + 1] == 0x1E);
    usb_hid_release(&state);

    usb_hid_init(&state, 0);
    assert(usb_hid_parse_descriptor(&state, wide_mouse_descriptor,
                                    sizeof(wide_mouse_descriptor)));
    const uint8_t wide_report[] = {3, 0xD4, 0xFE, 0xF4, 1};
    usb_hid_report(&state, wide_report, sizeof(wide_report));
    assert(mouse_x == -300 && mouse_y == 500);
    usb_hid_release(&state);
}

static unsigned append_report(uint8_t *destination, unsigned offset, uint8_t id,
                              const uint8_t *descriptor, unsigned length) {
    destination[offset++] = 0x85;                     /* Report ID global item */
    destination[offset++] = id;
    memcpy(destination + offset, descriptor, length);
    return offset + length;
}

static void test_composite_report_ids(void) {
    /* One HID interface contains four top-level collections: two independent
     * keyboard reports and two mouse reports. All share one input endpoint. */
    uint8_t descriptor[2 * sizeof(keyboard_descriptor) +
                       2 * sizeof(mouse_descriptor) + 8];
    unsigned length = append_report(descriptor, 0, 1, keyboard_descriptor,
                                    sizeof(keyboard_descriptor));
    length = append_report(descriptor, length, 2, mouse_descriptor,
                           sizeof(mouse_descriptor));
    length = append_report(descriptor, length, 3, keyboard_descriptor,
                           sizeof(keyboard_descriptor));
    length = append_report(descriptor, length, 4, mouse_descriptor,
                           sizeof(mouse_descriptor));
    assert(length == sizeof(descriptor));

    struct usb_hid_state state;
    usb_hid_init(&state, 0);
    assert(usb_hid_parse_descriptor(&state, descriptor, length));
    assert(state.has_keyboard && state.has_mouse && state.has_ids);
    assert(state.report_count == 4 && state.report_bytes == 9);

    unsigned start = scancode_count;
    uint8_t first_keyboard[9] = {1, 2, 0, 4};          /* Shift+A */
    uint8_t second_keyboard[9] = {3, 0, 0, 5};         /* B */
    uint8_t first_mouse[5] = {2, 1, 10, 0, 0};         /* Left */
    uint8_t second_mouse[5] = {4, 2, 0, 0, 0};         /* Right */
    usb_hid_report(&state, first_keyboard, sizeof(first_keyboard));
    usb_hid_report(&state, second_keyboard, sizeof(second_keyboard));
    assert(scancode_count == start + 3 && scancodes[start + 2] == 0x30);
    usb_hid_report(&state, first_mouse, sizeof(first_mouse));
    usb_hid_report(&state, second_mouse, sizeof(second_mouse));
    assert(scancode_count == start + 3 && mouse_buttons == 3);

    /* Releasing B must retain Shift+A and both mouse buttons. */
    second_keyboard[3] = 0;
    usb_hid_report(&state, second_keyboard, sizeof(second_keyboard));
    assert(scancode_count == start + 4 && scancodes[start + 3] == 0xB0);
    assert(mouse_buttons == 3);
    first_mouse[1] = 0;
    usb_hid_report(&state, first_mouse, sizeof(first_mouse));
    assert(mouse_buttons == 2 && scancode_count == start + 4);
    usb_hid_report(&state, first_keyboard, sizeof(first_keyboard));
    assert(scancode_count == start + 4);               /* A has no new make */
    assert(state.keys[0] & (1u << 4));                 /* A remains held */
    assert(state.keys[0xE1 >> 3] & (1u << (0xE1 & 7))); /* Shift remains held */

    /* Unknown IDs and truncated reports cannot release held state. */
    const uint8_t unknown[] = {99, 0, 0, 0, 0, 0, 0, 0, 0};
    usb_hid_report(&state, unknown, sizeof(unknown));
    usb_hid_report(&state, first_keyboard, 3);
    assert(scancode_count == start + 4 && mouse_buttons == 2);

    memset(first_keyboard + 1, 0, sizeof(first_keyboard) - 1);
    usb_hid_report(&state, first_keyboard, sizeof(first_keyboard));
    assert(scancode_count == start + 6 && mouse_buttons == 2);
    second_mouse[1] = 0;
    usb_hid_report(&state, second_mouse, sizeof(second_mouse));
    assert(mouse_buttons == 0 && scancode_count == start + 6);
    usb_hid_release(&state);
}

static void test_malformed_descriptor_fallback(void) {
    struct usb_hid_state state;
    /* A report ID of zero is invalid; reject even though a complete usable
     * keyboard collection precedes it. Preserve the original boot fallback. */
    uint8_t malformed[sizeof(keyboard_descriptor) + 2];
    memcpy(malformed, keyboard_descriptor, sizeof(keyboard_descriptor));
    malformed[sizeof(keyboard_descriptor)] = 0x85;
    malformed[sizeof(keyboard_descriptor) + 1] = 0;
    usb_hid_init(&state, 1);
    assert(!usb_hid_parse_descriptor(&state, malformed, sizeof(malformed)));
    assert(state.protocol == 1 && state.report_bytes == 8 && !state.parsed);
    assert(state.has_keyboard && !state.has_mouse && !state.field_count);

    unsigned start = scancode_count;
    const uint8_t boot_report[8] = {0, 0, 4};
    usb_hid_report(&state, boot_report, sizeof(boot_report));
    assert(scancode_count == start + 1 && scancodes[start] == 0x1E);
    usb_hid_release(&state);
    assert(scancode_count == start + 2 && scancodes[start + 1] == 0x9E);

    for (unsigned length = 0; length < sizeof(keyboard_descriptor); length++) {
        usb_hid_init(&state, 1);
        int parsed = usb_hid_parse_descriptor(&state, keyboard_descriptor, length);
        if (!parsed) assert(state.report_bytes == 8 && !state.parsed);
        usb_hid_release(&state);
    }
}

static void test_led_output_reports(void) {
    struct usb_hid_state state;
    uint8_t output[USB_HID_MAX_REPORT_BYTES];
    usb_hid_init(&state, 1);
    assert(usb_hid_led_report(&state, 0, 5, output, sizeof(output)) == 1);
    assert(output[0] == 5);                           /* Boot protocol LEDs */
    assert(!usb_hid_led_report(&state, 0, 5, output, 0));

    /* Input ID 1, Output ID 7: vendor padding precedes three reordered LEDs,
     * and trailing constant padding belongs to the same output report. */
    uint8_t descriptor[sizeof(keyboard_descriptor) + 64];
    unsigned length = append_report(descriptor, 0, 1, keyboard_descriptor,
                                    sizeof(keyboard_descriptor));
    const uint8_t leds[] = {
        0x85, 7, 0x06, 0, 0xFF, 0x09, 1,
        0x75, 3, 0x95, 1, 0x91, 1,                   /* 3 vendor bits */
        0x05, 8, 0x09, 3, 0x09, 1, 0x09, 2,         /* Scroll, Num, Caps */
        0x75, 1, 0x95, 3, 0x91, 2,
        0x75, 2, 0x95, 1, 0x91, 1,
    };
    memcpy(descriptor + length, leds, sizeof(leds)); length += sizeof(leds);
    assert(usb_hid_parse_descriptor(&state, descriptor, length));
    assert(state.led_count == 1 && state.leds[0].id == 7);
    assert(usb_hid_led_report(&state, 0, 3, output, sizeof(output)) == 2);
    assert(output[0] == 7 && output[1] == 0x30);       /* Num + Caps */
    assert(usb_hid_led_report(&state, 0, 4, output, sizeof(output)) == 2);
    assert(output[0] == 7 && output[1] == 8);          /* Scroll */
    assert(!usb_hid_led_report(&state, 1, 7, output, sizeof(output)));
    assert(!usb_hid_led_report(&state, 0, 7, output, 1));

    /* Unrelated Data fields must not be cleared by a whole-report LED write,
     * whether they occur before or after the LED fields. Input remains usable. */
    unsigned led_start = 2 + sizeof(keyboard_descriptor);
    descriptor[led_start + 12] = 2;                   /* Vendor Constant -> Data */
    assert(usb_hid_parse_descriptor(&state, descriptor, length));
    assert(state.has_keyboard && !usb_hid_led_report(&state, 0, 7, output, sizeof(output)));
    descriptor[led_start + 12] = 1;
    const uint8_t vendor_data[] = {0x06, 0, 0xFF, 0x09, 1, 0x75, 1, 0x95, 1, 0x91, 2};
    memcpy(descriptor + length, vendor_data, sizeof(vendor_data));
    assert(usb_hid_parse_descriptor(&state, descriptor, length + sizeof(vendor_data)));
    assert(state.has_keyboard && !usb_hid_led_report(&state, 0, 7, output, sizeof(output)));

    /* A standard unnumbered LED range and an independent second report. */
    length = append_report(descriptor, 0, 1, keyboard_descriptor,
                           sizeof(keyboard_descriptor));
    const uint8_t two_outputs[] = {
        0x85, 2, 0x05, 8, 0x19, 1, 0x29, 5,
        0x75, 1, 0x95, 5, 0x91, 2,
        0x75, 3, 0x95, 1, 0x91, 1,
        0x85, 3, 0x09, 2, 0x75, 8, 0x95, 1, 0x91, 2,
    };
    memcpy(descriptor + length, two_outputs, sizeof(two_outputs)); length += sizeof(two_outputs);
    assert(usb_hid_parse_descriptor(&state, descriptor, length));
    assert(state.led_count == 2);
    assert(usb_hid_led_report(&state, 0, 3, output, sizeof(output)) == 2);
    assert(output[0] == 2 && output[1] == 3);
    assert(usb_hid_led_report(&state, 1, 3, output, sizeof(output)) == 2);
    assert(output[0] == 3 && output[1] == 1);

    /* An overlarge vendor output cannot break otherwise usable input, or
     * expose a truncated LED report to the transport. */
    const uint8_t huge[] = {0x75, 32, 0x96, 0, 8, 0x91, 1};
    memcpy(descriptor + length, huge, sizeof(huge)); length += sizeof(huge);
    assert(usb_hid_parse_descriptor(&state, descriptor, length));
    assert(state.has_keyboard);
    assert(!usb_hid_led_report(&state, 1, 3, output, sizeof(output)));

    usb_hid_init(&state, 1);
    assert(usb_hid_parse_descriptor(&state, keyboard_descriptor, sizeof(keyboard_descriptor)));
    assert(state.led_count == 0);                     /* No invented Output */

    length = sizeof(keyboard_descriptor);
    memcpy(descriptor, keyboard_descriptor, length);
    const uint8_t standard_leds[] = {
        0x05, 8, 0x19, 1, 0x29, 5,
        0x75, 1, 0x95, 5, 0x91, 2,
        0x75, 3, 0x95, 1, 0x91, 1,
    };
    memcpy(descriptor + length, standard_leds, sizeof(standard_leds));
    assert(usb_hid_parse_descriptor(&state, descriptor, length + sizeof(standard_leds)));
    assert(!state.has_ids && state.led_count == 1);
    assert(usb_hid_led_report(&state, 0, 7, output, sizeof(output)) == 1);
    assert(output[0] == 7);
}

static void test_randomized_inputs(void) {
    /* Exercise bounds and arithmetic with deterministic malformed descriptors
     * and reports; sanitizers catch memory errors and undefined behavior. */
    struct usb_hid_state state;
    uint8_t data[200];
    uint32_t seed = 1;
    for (unsigned iteration = 0; iteration < 100000; iteration++) {
        unsigned length = iteration % sizeof(data);
        for (unsigned byte = 0; byte < length; byte++) {
            seed = seed * 1664525u + 1013904223u;
            data[byte] = (uint8_t)(seed >> 24);
        }
        usb_hid_init(&state, iteration % 3);
        usb_hid_parse_descriptor(&state, data, length);
        usb_hid_report(&state, data, length);
        uint8_t output[USB_HID_MAX_REPORT_BYTES];
        for (unsigned i = 0; i < state.led_count; i++)
            usb_hid_led_report(&state, i, seed, output, sizeof(output));
        usb_hid_release(&state);
        scancode_count = 0;
    }
}

int main(void) {
    test_keyboard_repeat_and_ownership();
    test_mouse_and_ownership();
    test_nkro_and_wide_axes();
    test_composite_report_ids();
    test_malformed_descriptor_fallback();
    test_led_output_reports();
    test_randomized_inputs();
    puts("HID tests passed");
    return 0;
}

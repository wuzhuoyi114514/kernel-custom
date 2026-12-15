#ifndef USB_HID_H
#define USB_HID_H

#include <stdint.h>

/* Deliberate resource limits; descriptors exceeding them are rejected. */
#define USB_HID_MAX_REPORT_BYTES 256u
#define USB_HID_MAX_REPORTS 8u
#define USB_HID_MAX_FIELDS 32u
#define USB_HID_MAX_USAGES 16u

struct usb_hid_field {
    uint16_t offset, count, usage_min, usage_max;
    int32_t logical_min, logical_max;
    uint16_t usages[USB_HID_MAX_USAGES];
    uint8_t bits, report, page, flags, usage_count;
};

struct usb_hid_report_state {
    uint16_t bits;
    uint8_t id, buttons, keys[32];
};

struct usb_hid_led_report {
    uint16_t bits, offsets[3];
    uint8_t id, widths[3];
};

struct usb_hid_state {
    struct usb_hid_field fields[USB_HID_MAX_FIELDS];
    struct usb_hid_report_state reports[USB_HID_MAX_REPORTS];
    struct usb_hid_led_report leds[USB_HID_MAX_REPORTS];
    uint8_t keys[32];
    uint16_t report_bytes;
    uint8_t protocol, parsed, has_ids, report_count, field_count;
    uint8_t has_keyboard, has_mouse, buttons, repeat_key;
    uint8_t led_count;
    uint32_t repeat_ms;
};

/* protocol is 1 for boot keyboard, 2 for boot mouse, 0 for report-only HID.
 * Initialize once before descriptor parsing. Failed parses retain boot fallback.
 * Do not initialize a live state: release it first to release held input.
 * Descriptor parsing uses a shared scratch area: serialize parser calls, as
 * usb_poll does for all host controllers. Report processing can run independently. */
void usb_hid_init(struct usb_hid_state *state, uint8_t protocol);
int usb_hid_parse_descriptor(struct usb_hid_state *state,
                             const uint8_t *descriptor, uint32_t length);
/* Enumeration and lock LEDs use the same class requests on every transport.
 * A transport supplies a DMA-safe scratch buffer and a synchronous EP0 call. */
typedef int (*usb_control_fn)(uint32_t device, uint8_t type, uint8_t request,
                              uint16_t value, uint16_t index, uint16_t bytes, void *buffer);
int usb_hid_configure(struct usb_hid_state *state, uint8_t protocol, uint8_t interface,
                      uint16_t length, uint16_t capacity, uint32_t device,
                      usb_control_fn control, uint8_t *scratch);
int usb_hid_set_leds(const struct usb_hid_state *state, uint8_t leds, uint8_t interface,
                     uint32_t device, usb_control_fn control, uint8_t *scratch);
void usb_hid_report(struct usb_hid_state *state, const uint8_t *data, uint32_t length);
void usb_hid_release(struct usb_hid_state *state);
/* Elapsed milliseconds, independent of the device's interrupt/report cadence. */
void usb_hid_tick(struct usb_hid_state *state, uint32_t elapsed_ms);

/* Encode Num/Caps/Scroll Lock (bits 0/1/2) in an Output report. Returns the
 * wire length, including a Report ID prefix when present, or zero if absent.
 * Transport sends this with SET_REPORT(Output, report ID) in process context. */
uint32_t usb_hid_led_report(const struct usb_hid_state *state, uint32_t index,
                            uint8_t leds, uint8_t *buffer, uint32_t capacity);

#endif

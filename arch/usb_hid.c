/* Bounded HID input descriptor interpreter for keyboards and relative mice.
 * USB transport and endpoint lifetime belong to the host-controller driver. */
#include "usb_hid.h"
#include "usb.h"
#include "mouse.h"
#include "string.h"

#define HID_VARIABLE 2u
#define HID_RELATIVE 4u
#define REPEAT_DELAY_MS 500u
#define REPEAT_RATE_MS 50u

/* Count interface owners so unplugging one keyboard cannot release a modifier
 * that is still held on a second keyboard. These counters exclude PS/2 input. */
static uint16_t key_owners[256];
static uint16_t button_owners[8];

static const uint8_t usage_scancodes[256] = {
    [0x04]=0x1E, [0x05]=0x30, [0x06]=0x2E, [0x07]=0x20,
    [0x08]=0x12, [0x09]=0x21, [0x0A]=0x22, [0x0B]=0x23,
    [0x0C]=0x17, [0x0D]=0x24, [0x0E]=0x25, [0x0F]=0x26,
    [0x10]=0x32, [0x11]=0x31, [0x12]=0x18, [0x13]=0x19,
    [0x14]=0x10, [0x15]=0x13, [0x16]=0x1F, [0x17]=0x14,
    [0x18]=0x16, [0x19]=0x2F, [0x1A]=0x11, [0x1B]=0x2D,
    [0x1C]=0x15, [0x1D]=0x2C,
    [0x1E]=0x02, [0x1F]=0x03, [0x20]=0x04, [0x21]=0x05,
    [0x22]=0x06, [0x23]=0x07, [0x24]=0x08, [0x25]=0x09,
    [0x26]=0x0A, [0x27]=0x0B, [0x28]=0x1C, [0x29]=0x01,
    [0x2A]=0x0E, [0x2B]=0x0F, [0x2C]=0x39, [0x2D]=0x0C,
    [0x2E]=0x0D, [0x2F]=0x1A, [0x30]=0x1B, [0x31]=0x2B,
    [0x32]=0x2B, [0x33]=0x27, [0x34]=0x28, [0x35]=0x29,
    [0x36]=0x33, [0x37]=0x34, [0x38]=0x35, [0x39]=0x3A,
    [0x3A]=0x3B, [0x3B]=0x3C, [0x3C]=0x3D, [0x3D]=0x3E,
    [0x3E]=0x3F, [0x3F]=0x40, [0x40]=0x41, [0x41]=0x42,
    [0x42]=0x43, [0x43]=0x44, [0x44]=0x57, [0x45]=0x58,
    [0x47]=0x46, [0x49]=0x52, [0x4A]=0x47, [0x4B]=0x49,
    [0x4C]=0x53, [0x4D]=0x4F, [0x4E]=0x51, [0x4F]=0x4D,
    [0x50]=0x4B, [0x51]=0x50, [0x52]=0x48, [0x53]=0x45,
    [0x54]=0x35, [0x55]=0x37, [0x56]=0x4A, [0x57]=0x4E,
    [0x58]=0x1C, [0x59]=0x4F, [0x5A]=0x50, [0x5B]=0x51,
    [0x5C]=0x4B, [0x5D]=0x4C, [0x5E]=0x4D, [0x5F]=0x47,
    [0x60]=0x48, [0x61]=0x49, [0x62]=0x52, [0x63]=0x53,
    [0x64]=0x56, [0x65]=0x5D,
    [0xE0]=0x1D, [0xE1]=0x2A, [0xE2]=0x38, [0xE3]=0x5B,
    [0xE4]=0x1D, [0xE5]=0x36, [0xE6]=0x38, [0xE7]=0x5C,
};

static int bit_get(const uint8_t *bits, uint32_t key) {
    return (bits[key >> 3] >> (key & 7u)) & 1u;
}
static void bit_set(uint8_t *bits, uint32_t key) {
    bits[key >> 3] |= 1u << (key & 7u);
}
static void feed_key(uint32_t usage, int release) {
    uint8_t sc = usage_scancodes[usage];
    if (!sc) return;
    if ((usage >= 0x49 && usage <= 0x52) || usage == 0x54 ||
        usage == 0x58 || usage == 0x65 || usage == 0xE3 ||
        usage == 0xE4 || usage == 0xE6 || usage == 0xE7)
        keyboard_feed_scancode(0xE0);
    keyboard_feed_scancode(sc | (release ? 0x80u : 0));
}
static int repeatable(uint32_t usage) {
    return usage >= 4 && usage < 0xE0 && usage != 0x39 && usage != 0x47 &&
           usage != 0x53 && usage_scancodes[usage];
}
static void commit_keys(struct usb_hid_state *state, const uint8_t *keys) {
    /* Modifiers precede ordinary makes, so Shift+A in one report yields A. */
    for (uint32_t phase = 0; phase < 2; phase++) {
        uint32_t first = phase ? 0 : 0xE0, end = phase ? 0xE0 : 0xE8;
        for (uint32_t key = first; key < end; key++) {
            int before = bit_get(state->keys, key), after = bit_get(keys, key);
            if (before == after) continue;
            if (after) {
                if (key_owners[key]++ == 0) feed_key(key, 0);
                if (repeatable(key)) {
                    state->repeat_key = key;
                    state->repeat_ms = REPEAT_DELAY_MS;
                }
            } else {
                if (key_owners[key] && --key_owners[key] == 0) feed_key(key, 1);
                if (state->repeat_key == key) state->repeat_key = 0;
            }
        }
    }
    memcpy(state->keys, keys, sizeof(state->keys));
}
static void commit_mouse(struct usb_hid_state *state, int dx, int dy, int wheel, uint8_t buttons) {
    uint8_t merged = 0;
    int changed = buttons != state->buttons;
    for (uint32_t bit = 0; bit < 8; bit++) {
        uint8_t mask = 1u << bit;
        if ((buttons & mask) && !(state->buttons & mask)) button_owners[bit]++;
        if (!(buttons & mask) && (state->buttons & mask) && button_owners[bit]) button_owners[bit]--;
        if (button_owners[bit]) merged |= mask;
    }
    state->buttons = buttons;
    if (wheel > 127) wheel = 127;
    if (wheel < -127) wheel = -127;
    if (dx || dy || wheel || changed) mouse_feed_event_ex(dx, dy, wheel, merged);
}

void usb_hid_init(struct usb_hid_state *state, uint8_t protocol) {
    memset(state, 0, sizeof(*state));
    state->protocol = protocol;
    state->has_keyboard = protocol == 1;
    state->has_mouse = protocol == 2;
    state->report_bytes = protocol == 1 ? 8 : protocol == 2 ? 3 : 0;
    if (protocol == 1) {
        state->led_count = 1;
        state->leds[0].bits = 8;
        for (uint32_t i = 0; i < 3; i++) {
            state->leds[0].offsets[i] = i;
            state->leds[0].widths[i] = 1;
        }
    }
}

struct globals {
    uint32_t page, size, count;
    int32_t logical_min, logical_max;
    uint8_t id;
};
struct locals {
    uint32_t usages[USB_HID_MAX_USAGES], min, max;
    uint8_t count, has_range;
};
static uint32_t item_value(const uint8_t *data, uint32_t size) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < size; i++) value |= (uint32_t)data[i] << (i * 8u);
    return value;
}
static int32_t signed_value(uint32_t value, uint32_t size) {
    if (size && size < 4 && (value & (1u << (size * 8u - 1u))))
        value |= ~((1u << (size * 8u)) - 1u);
    return (int32_t)value;
}
static uint32_t full_usage(uint32_t value, uint32_t size, uint32_t page) {
    return size == 4 ? value : (page << 16) | value;
}
static uint16_t field_usage(const struct usb_hid_field *field, uint32_t index) {
    if (field->usage_count) {
        if (index >= field->usage_count) index = field->usage_count - 1u;
        return field->usages[index];
    }
    uint32_t usage = field->usage_min + index;
    return usage > field->usage_max ? field->usage_max : usage;
}
static int report_index(struct usb_hid_state *state, uint8_t id) {
    for (uint32_t i = 0; i < state->report_count; i++)
        if (state->reports[i].id == id) return (int)i;
    if (state->report_count == USB_HID_MAX_REPORTS) return -1;
    uint32_t i = state->report_count++;
    state->reports[i].id = id;
    return (int)i;
}

/* Output reports have their own bit offsets, independent of Input reports.
 * Keep offsets even for vendor fields preceding LEDs. Unsupported Output
 * layouts simply omit LED support without rejecting usable keyboard input. */
static void parse_leds(struct usb_hid_state *state, const struct globals *global,
                       const struct locals *local, uint32_t flags, uint32_t *positions,
                       uint8_t *blocked) {
    uint32_t start = positions[global->id];
    uint32_t limit = (USB_HID_MAX_REPORT_BYTES - (global->id != 0)) * 8u;
    uint32_t bits = 0;
    if (global->size && global->size <= 32 && global->count <= 2048)
        bits = global->size * global->count;
    uint32_t end = !bits || bits > limit || start > limit - bits ? UINT32_MAX : start + bits;
    positions[global->id] = end;
    struct usb_hid_led_report *report = NULL;
    for (uint32_t i = 0; i < state->led_count; i++)
        if (state->leds[i].id == global->id) report = &state->leds[i];
    if (end == UINT32_MAX) blocked[global->id] = 1;
    /* SET_REPORT writes the whole report. Never zero unrelated device
     * settings just because LEDs happen to share their Output report ID. */
    if (!(flags & 1u)) {
        if (!(flags & HID_VARIABLE) ||
            (local->has_range && (local->has_range != 3 || local->max < local->min)))
            blocked[global->id] = 1;
        for (uint32_t i = 0; i < global->count && i < 2048; i++) {
            uint32_t usage = global->page << 16;
            if (local->count) usage = local->usages[i < local->count ? i : local->count - 1u];
            else if (local->has_range == 3 && local->max >= local->min)
                usage = local->min + (i < local->max - local->min ? i : local->max - local->min);
            /* Compose/Kana LEDs are known outputs, held off by this kernel. */
            if ((usage >> 16) != 8 || !(usage & 0xFFFFu) || (usage & 0xFFFFu) > 5)
                blocked[global->id] = 1;
        }
    }
    if (report) report->bits = blocked[global->id] ? 0 : end;
    if (blocked[global->id] || (flags & 3u) != HID_VARIABLE) return;
    for (uint32_t i = 0; i < global->count; i++) {
        uint32_t usage = global->page << 16;
        if (local->count) usage = local->usages[i < local->count ? i : local->count - 1u];
        else if (local->has_range) usage = local->min + (i < local->max - local->min ? i : local->max - local->min);
        if ((usage >> 16) != 8 || (usage & 0xFFFFu) < 1 || (usage & 0xFFFFu) > 3) continue;
        if (!report) {
            if (state->led_count == USB_HID_MAX_REPORTS) return;
            report = &state->leds[state->led_count++];
            report->id = global->id;
            report->bits = end;
        }
        uint32_t led = (usage & 0xFFFFu) - 1u;
        report->offsets[led] = start + i * global->size;
        report->widths[led] = global->size;
    }
}

int usb_hid_parse_descriptor(struct usb_hid_state *state, const uint8_t *data, uint32_t length) {
    /* Parsing occurs at enumeration, before any report is accepted. Keep boot
     * fallback intact on malformed or unsupported descriptors. The USB busy
     * gate serializes enumeration; this scratch workspace is non-reentrant.
     * Keep it off the 4 KiB process kernel stack used during hotplug. */
    static struct usb_hid_state next;
    static uint32_t output_positions[256];
    static uint8_t output_blocked[256];
    memset(&next, 0, sizeof(next));
    memset(output_positions, 0, sizeof(output_positions));
    memset(output_blocked, 0, sizeof(output_blocked));
    next.protocol = state->protocol;
    struct globals global = {0}, stack[4];
    struct locals local = {0};
    uint32_t depth = 0, collections = 0;
    int mouse_x = 0, mouse_y = 0;
    if (!data || !length || length > 4096) return 0;
    for (uint32_t offset = 0; offset < length;) {
        uint8_t prefix = data[offset++];
        if (prefix == 0xFE) return 0; /* long items are outside this interpreter */
        uint32_t size = prefix & 3u;
        if (size == 3) size = 4;
        if (size > length - offset) return 0;
        uint32_t value = item_value(data + offset, size);
        offset += size;
        uint32_t type = (prefix >> 2) & 3u, tag = prefix >> 4;
        if (type == 1) {
            switch (tag) {
            case 0: if (value > 0xFFFFu) return 0; global.page = value; break;
            case 1: global.logical_min = signed_value(value, size); break;
            case 2: global.logical_max = global.logical_min < 0 ? signed_value(value, size) : (int32_t)value; break;
            case 7: global.size = value; break;
            case 8:
                if (!value || value > 255u) return 0;
                global.id = value; next.has_ids = 1; break;
            case 9: global.count = value; break;
            case 10:
                if (depth == 4) return 0;
                stack[depth++] = global; break;
            case 11:
                if (!depth) return 0;
                global = stack[--depth]; break;
            default: break;
            }
        } else if (type == 2) {
            switch (tag) {
            case 0:
                if (local.count == USB_HID_MAX_USAGES) return 0;
                local.usages[local.count++] = full_usage(value, size, global.page); break;
            case 1:
                local.min = full_usage(value, size, global.page); local.has_range |= 1; break;
            case 2:
                local.max = full_usage(value, size, global.page); local.has_range |= 2; break;
            case 10: return 0; /* alternate usage sets */
            default: break;
            }
        } else if (type == 0) {
            if (tag == 10) {
                if (++collections > 16) return 0;
            } else if (tag == 12) {
                if (!collections) return 0;
                collections--;
            } else if (tag == 9) {
                parse_leds(&next, &global, &local, value, output_positions, output_blocked);
            } else if (tag == 8) {
                if (!global.size || global.size > 32 || !global.count || global.count > 2048)
                    return 0;
                int ri = report_index(&next, global.id);
                if (ri < 0) return 0;
                uint32_t bits = global.size * global.count;
                uint32_t limit = (USB_HID_MAX_REPORT_BYTES - (global.id != 0)) * 8u;
                if (bits > limit || next.reports[ri].bits > limit - bits) return 0;
                uint32_t start = next.reports[ri].bits;
                next.reports[ri].bits += bits;
                if (!(value & 1u)) {
                    uint32_t page = global.page;
                    if (local.has_range && (local.has_range != 3 || local.max < local.min ||
                        (local.min >> 16) != (local.max >> 16))) return 0;
                    if (local.count) page = local.usages[0] >> 16;
                    else if (local.has_range) page = local.min >> 16;
                    if (page == 7 || page == 9 || page == 1) {
                        if (next.field_count == USB_HID_MAX_FIELDS) return 0;
                        struct usb_hid_field *field = &next.fields[next.field_count++];
                        field->offset = start; field->count = global.count;
                        field->bits = global.size; field->report = ri;
                        field->page = page; field->flags = value;
                        field->logical_min = global.logical_min; field->logical_max = global.logical_max;
                        field->usage_min = local.min & 0xFFFFu; field->usage_max = local.max & 0xFFFFu;
                        field->usage_count = local.count;
                        for (uint32_t i = 0; i < local.count; i++) {
                            if ((local.usages[i] >> 16) != page) return 0;
                            field->usages[i] = local.usages[i] & 0xFFFFu;
                        }
                        if (page == 7) next.has_keyboard = 1;
                        if (page == 1 && (value & HID_VARIABLE) && (value & HID_RELATIVE)) {
                            for (uint32_t i = 0; i < field->count; i++) {
                                uint16_t usage = field_usage(field, i);
                                if (usage == 0x30) mouse_x = 1;
                                if (usage == 0x31) mouse_y = 1;
                            }
                        }
                    }
                }
            }
            memset(&local, 0, sizeof(local));
        }
    }
    if (collections || depth) return 0;
    next.has_mouse = mouse_x && mouse_y;
    if (!next.has_keyboard && !next.has_mouse) return 0;
    for (uint32_t i = 0; i < next.report_count; i++) {
        if (next.has_ids && !next.reports[i].id) return 0;
        uint32_t bytes = (next.reports[i].bits + 7u) / 8u + next.has_ids;
        if (bytes > next.report_bytes) next.report_bytes = bytes;
    }
    next.parsed = 1;
    *state = next;
    return 1;
}

uint32_t usb_hid_led_report(const struct usb_hid_state *state, uint32_t index,
                            uint8_t leds, uint8_t *buffer, uint32_t capacity) {
    if (!buffer || index >= state->led_count) return 0;
    const struct usb_hid_led_report *report = &state->leds[index];
    if (!report->bits || (state->has_ids && !report->id)) return 0;
    uint32_t prefix = state->has_ids != 0;
    uint32_t bytes = (report->bits + 7u) / 8u + prefix;
    if (bytes > capacity) return 0;
    memset(buffer, 0, bytes);
    if (prefix) buffer[0] = report->id;
    for (uint32_t i = 0; i < 3; i++) {
        if (!(leds & (1u << i)) || !report->widths[i]) continue;
        uint32_t bit = report->offsets[i];
        buffer[prefix + bit / 8u] |= 1u << (bit & 7u);
    }
    return bytes;
}

static uint32_t extract(const uint8_t *data, uint32_t offset, uint32_t bits) {
    uint32_t value = 0;
    for (uint32_t bit = 0; bit < bits; bit++)
        value |= ((uint32_t)(data[(offset + bit) >> 3] >> ((offset + bit) & 7u)) & 1u) << bit;
    return value;
}
static int32_t field_value(const struct usb_hid_field *field, uint32_t value) {
    if (field->logical_min < 0 && field->bits < 32 && (value & (1u << (field->bits - 1u))))
        value |= ~((1u << field->bits) - 1u);
    return (int32_t)value;
}
void usb_hid_report(struct usb_hid_state *state, const uint8_t *data, uint32_t length) {
    if (!data) return;
    if (!state->parsed) {
        if (state->protocol == 1 && length >= 8) {
            uint8_t keys[32] = {0};
            for (uint32_t i = 2; i < 8; i++) {
                if (data[i] >= 1 && data[i] <= 3) return; /* rollover retains keys */
                if (data[i]) bit_set(keys, data[i]);
            }
            for (uint32_t i = 0; i < 8; i++) if (data[0] & (1u << i)) bit_set(keys, 0xE0 + i);
            commit_keys(state, keys);
        } else if (state->protocol == 2 && length >= 3) {
            commit_mouse(state, (int)(int8_t)data[1], (int)(int8_t)data[2], 0, data[0] & 7u);
        }
        return;
    }
    if (!length) return;
    uint8_t id = state->has_ids ? *data++ : 0;
    if (state->has_ids) length--;
    uint32_t ri;
    for (ri = 0; ri < state->report_count; ri++) if (state->reports[ri].id == id) break;
    if (ri == state->report_count || length < (state->reports[ri].bits + 7u) / 8u) return;
    uint8_t keys[32] = {0}, buttons = 0;
    int dx = 0, dy = 0, wheel = 0, keyboard = 0, mouse = 0;
    for (uint32_t fi = 0; fi < state->field_count; fi++) {
        const struct usb_hid_field *field = &state->fields[fi];
        if (field->report != ri) continue;
        for (uint32_t i = 0; i < field->count; i++) {
            uint32_t raw = extract(data, field->offset + i * field->bits, field->bits);
            uint16_t usage = field_usage(field, i);
            if (field->page == 7) {
                keyboard = 1;
                if (field->flags & HID_VARIABLE) {
                    if (raw && usage >= 1 && usage <= 3) return;
                    if (raw && usage >= 4 && usage < 256) bit_set(keys, usage);
                } else {
                    int32_t selector = field_value(field, raw);
                    if (selector < field->logical_min || selector > field->logical_max) continue;
                    uint32_t index = (uint32_t)selector - (uint32_t)field->logical_min;
                    uint32_t count = field->usage_count ? field->usage_count :
                                     (uint32_t)field->usage_max - field->usage_min + 1u;
                    if (index >= count) continue;
                    usage = field_usage(field, index);
                    if (usage >= 1 && usage <= 3) return;
                    if (usage >= 4 && usage < 256) bit_set(keys, usage);
                }
            } else if (state->has_mouse && field->page == 9 && (field->flags & HID_VARIABLE)) {
                mouse = 1;
                if (raw && usage >= 1 && usage <= 8) buttons |= 1u << (usage - 1u);
            } else if (state->has_mouse && field->page == 1 &&
                       (field->flags & HID_VARIABLE) && (field->flags & HID_RELATIVE)) {
                int32_t value = field_value(field, raw);
                /* Prevent signed overflow in malformed or unusually wide axes. */
                if (value > 32767) value = 32767;
                if (value < -32767) value = -32767;
                if (usage == 0x30) { dx += value; mouse = 1; }
                if (usage == 0x31) { dy += value; mouse = 1; }
                if (usage == 0x38) { wheel += value; mouse = 1; }
            }
        }
    }
    if (keyboard) {
        memcpy(state->reports[ri].keys, keys, sizeof(keys));
        memset(keys, 0, sizeof(keys));
        for (uint32_t i = 0; i < state->report_count; i++)
            for (uint32_t b = 0; b < sizeof(keys); b++) keys[b] |= state->reports[i].keys[b];
        commit_keys(state, keys);
    }
    if (mouse) {
        state->reports[ri].buttons = buttons;
        for (uint32_t i = 0; i < state->report_count; i++) buttons |= state->reports[i].buttons;
        commit_mouse(state, dx, dy, wheel, buttons);
    }
}
void usb_hid_release(struct usb_hid_state *state) {
    uint8_t keys[32] = {0};
    commit_keys(state, keys);
    commit_mouse(state, 0, 0, 0, 0);
    for (uint32_t i = 0; i < state->report_count; i++) {
        memset(state->reports[i].keys, 0, sizeof(state->reports[i].keys));
        state->reports[i].buttons = 0;
    }
    state->repeat_key = 0;
    state->repeat_ms = 0;
}
void usb_hid_tick(struct usb_hid_state *state, uint32_t elapsed_ms) {
    if (!state->repeat_key || !bit_get(state->keys, state->repeat_key)) return;
    if (elapsed_ms < state->repeat_ms) {
        state->repeat_ms -= elapsed_ms;
        return;
    }
    /* At most one repeat per poll; long scheduling gaps cannot flood input. */
    feed_key(state->repeat_key, 0);
    state->repeat_ms = REPEAT_RATE_MS;
}

int usb_hid_configure(struct usb_hid_state *state, uint8_t protocol, uint8_t interface,
                      uint16_t length, uint16_t capacity, uint32_t device,
                      usb_control_fn control, uint8_t *scratch) {
    int boot = protocol == USB_PROTOCOL_KEYBOARD || protocol == USB_PROTOCOL_MOUSE;
    usb_hid_init(state, protocol);
    int parsed = length && length <= 4096 &&
        control(device, 0x81, 6, 0x2200, interface, length, scratch) == length &&
        usb_hid_parse_descriptor(state, scratch, length) && state->report_bytes <= capacity;
    if (parsed && boot && control(device, 0x21, 11, 1, interface, 0, NULL) < 0) parsed = 0;
    if (!parsed) {
        if (!boot || control(device, 0x21, 11, 0, interface, 0, NULL) < 0) return 0;
        /* Only switch the decoder once SET_PROTOCOL(Boot) succeeded. */
        usb_hid_init(state, protocol);
        if (state->report_bytes > capacity) return 0;
    }
    (void)control(device, 0x21, 10, 0, interface, 0, NULL); /* SET_IDLE is optional. */
    return 1;
}

int usb_hid_set_leds(const struct usb_hid_state *state, uint8_t leds, uint8_t interface,
                     uint32_t device, usb_control_fn control, uint8_t *scratch) {
    int sent = 0;
    for (uint32_t i = 0; i < state->led_count; i++) {
        uint32_t bytes = usb_hid_led_report(state, i, leds, scratch, USB_HID_MAX_REPORT_BYTES);
        if (!bytes) continue;
        if (control(device, 0x21, 9, 0x200u | state->leds[i].id, interface, bytes, scratch) < 0)
            return -1;
        sent++;
    }
    return sent;
}

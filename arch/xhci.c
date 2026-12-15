/* xHCI polling host and HID/hub class driver.
 * Static, coherent, identity-mapped DMA below 4 GiB. IRQ-time service never
 * waits or enumerates; topology changes are serviced from input syscalls.
 * One controller, bounded device/endpoint resources, USB2/USB3 root ports. */
#include <stdint.h>
#include <stddef.h>
#include "string.h"
#include "usb.h"
#include "usb_hid.h"
#include "keyboard.h"
#include "pci.h"
#include "memory.h"
#include "debug.h"
#include "io.h"

#define MAX_SLOTS 16u
#define MAX_ENDPOINTS 32u
/* Intel A2AF hosts request 34 pages. Keep a bounded static DMA pool with
 * room for these hosts; the 64-bit pointer array still fits in one page. */
#define MAX_SCRATCH 64u
#define MAX_PORTS 255u
#define RING_SIZE 256u
#define CONFIG_BYTES 4096u
#define TRB_TYPE(t) ((uint32_t)(t) << 10)
#define PORT_CCS 1u
#define PORT_PED 2u
#define PORT_PR (1u << 4)
#define PORT_PP (1u << 9)
#define PORT_CSC (1u << 17)
#define PORT_CHANGES (0x7Fu << 17)
#define PORT_WPR (1u << 31)
#define STS_CNR (1u << 11)

struct trb { uint32_t lo, hi, status, control; } __attribute__((aligned(16)));
struct erst_entry { uint64_t address; uint32_t size, reserved; } __attribute__((packed));
struct ring { struct trb trbs[RING_SIZE]; uint32_t enqueue, cycle; } __attribute__((aligned(4096)));
struct device {
    struct ring control;
    uint32_t route;
    uint8_t used, parent, parent_port, root, depth, speed, kind;
    uint8_t hub_ports, hub_ss, hub_multi, tt_hub, tt_port, tt_time;
    uint8_t scan, failed;
};
struct endpoint {
    struct ring ring;
    struct usb_hid_state hid;
    uint8_t report[USB_HID_MAX_REPORT_BYTES] __attribute__((aligned(256)));
    uint32_t target;
    uint16_t bytes, report_descriptor;
    uint8_t slot, dci, interface, protocol, interval, burst, mult;
    uint16_t mps, esit;
    uint8_t active, pending, recover, hub, errors, bulk, completion;
    uint8_t leds, leds_synced, leds_disabled;
};
#ifdef AG_NATIVE64
static struct endpoint *bulk_in, *bulk_out;
#endif
static struct ring cmd_ring;
static struct device devices[MAX_SLOTS + 1];
static struct endpoint endpoints[MAX_ENDPOINTS];
static volatile struct trb events[RING_SIZE] __attribute__((aligned(4096)));
static struct erst_entry erst __attribute__((aligned(64)));
static uint64_t dcbaa[MAX_SLOTS + 1] __attribute__((aligned(4096)));
static uint64_t scratch_addresses[MAX_SCRATCH] __attribute__((aligned(4096)));
static uint8_t scratch_pages[MAX_SCRATCH][4096] __attribute__((aligned(4096)));
_Static_assert(sizeof(scratch_addresses) <= 4096u, "scratchpad array must fit in a DMA page");
/* xHCI 6, Table 6-1: a Device Context must not cross a DMA page.
 * A page-aligned base and 2048-byte stride keep both 32/64-byte formats in
 * one 4 KiB page; cache-line alignment alone is insufficient. */
static uint8_t device_contexts[MAX_SLOTS + 1][2048] __attribute__((aligned(4096)));
static uint8_t input_context[2112] __attribute__((aligned(4096)));
static uint8_t descriptors[CONFIG_BYTES] __attribute__((aligned(4096)));
static uint8_t hid_descriptor[4096] __attribute__((aligned(4096)));
static uint8_t hub_status[8] __attribute__((aligned(64)));
static uint8_t led_report[USB_HID_MAX_REPORT_BYTES] __attribute__((aligned(256)));
static uintptr_t cap, op, runtime, doorbells;
static uint32_t context_size, max_ports, max_slots, event_index, event_cycle;
static uint32_t command_target, command_cc, command_slot;
static uint32_t transfer_target, transfer_cc, transfer_actual, transfer_size, transfer_slot;
static uint32_t elapsed_ms, next_scan;
static uint8_t port_major[MAX_PORTS], port_slot_type[MAX_PORTS];
static uint8_t port_speeds[MAX_PORTS][16], root_slot[MAX_PORTS], root_seen[MAX_PORTS];
static uint32_t root_retry[MAX_PORTS];
static int running, busy, controller_fault, port_power_control;
static const char *input_error;
static uint32_t input_error_detail, controller_pci_id, mmio_low, mmio_high;

static void record_error(const char *reason, uint32_t detail) {
    if (input_error) return; /* Preserve the cause across cleanup failures. */
    input_error = reason;
    input_error_detail = detail;
    dbg_warn("xhci", reason);
    dbg_warn_kv("xhci", "failure detail", detail);
}

#ifdef XHCI_HOST_TEST
extern uint32_t xhci_test_rd(uintptr_t address);
extern void xhci_test_wr(uintptr_t address, uint32_t value);
extern bool xhci_test_delay(uint32_t milliseconds);
static uint32_t rd(uintptr_t address) { return xhci_test_rd(address); }
static void wr(uintptr_t address, uint32_t value) { xhci_test_wr(address, value); }
#else
static uint32_t rd(uintptr_t address) { return *(volatile uint32_t *)address; }
static void wr(uintptr_t address, uint32_t value) { *(volatile uint32_t *)address = value; }
#endif
static void wr64(uintptr_t address, uint64_t value) {
    wr(address, (uint32_t)value); wr(address + 4, (uint32_t)(value >> 32));
}
static bool delay_ms(uint32_t milliseconds) {
#ifdef XHCI_HOST_TEST
    return xhci_test_delay(milliseconds);
#else
    uint8_t speaker = inb(0x61);
    if (speaker == 0xFF) { record_error("PIT channel 2 unavailable", speaker); return false; }
    while (milliseconds--) {
        outb(0x61, speaker & ~3u); outb(0x43, 0xB0);
        outb(0x42, 1194u & 255u); outb(0x42, 1194u >> 8);
        outb(0x61, (speaker & ~3u) | 1u);
        uint32_t guard = 1000000;
        while (!(inb(0x61) & 0x20u) && --guard) __asm__ volatile("pause");
        if (!guard) {
            outb(0x61, speaker);
            record_error("PIT channel 2 timeout", 0);
            return false;
        }
    }
    outb(0x61, speaker); return true;
#endif
}
static bool wait_bits(uintptr_t address, uint32_t mask, uint32_t wanted, uint32_t milliseconds) {
    for (uint32_t i = 0; i < milliseconds; i++) {
        if ((rd(address) & mask) == wanted) return true;
        if (!delay_ms(1)) return false;
    }
    return (rd(address) & mask) == wanted;
}
static void stop_controller(void) {
    record_error("controller stopped", rd(op + 4u));
    running = 0;
    for (uint32_t i = 0; i < MAX_ENDPOINTS; i++) {
        if (endpoints[i].active && !endpoints[i].hub) usb_hid_release(&endpoints[i].hid);
        endpoints[i].active = 0;
    }
    /* Never reuse DMA buffers after a timeout unless the HC has stopped. */
    wr(op, rd(op) & ~1u);
    if (!wait_bits(op + 4u, 1u, 1u, 500)) dbg_warn("xhci", "halt failed");
}
static bool map_mmio(uint32_t base, uint32_t size) {
    if (!base || !size || (uint64_t)base + size + 4095u >= 0x100000000ULL) return false;
#ifdef AG_NATIVE64
    return paging_map_mmio64(base, size);
#else
    uint32_t end = (base + size + 4095u) & ~4095u;
    for (uint32_t address = base & ~4095u; address < end; address += 4096u)
        page_map(kernel_pd, address, address, PAGE_WRITE | PAGE_PCD | PAGE_PWT);
    paging_switch_directory(kernel_pd);
    return true;
#endif
}
static void ring_init(struct ring *ring) {
    memset(ring, 0, sizeof(*ring)); ring->cycle = 1;
    ring->trbs[RING_SIZE - 1].lo = (uint32_t)(uintptr_t)ring->trbs;
    ring->trbs[RING_SIZE - 1].control = TRB_TYPE(6) | 2u;
}
static uint32_t ring_put(struct ring *ring, uint32_t lo, uint32_t hi, uint32_t status, uint32_t flags) {
    struct trb *entry = &ring->trbs[ring->enqueue];
    entry->lo = lo; entry->hi = hi; entry->status = status;
    __asm__ volatile("" ::: "memory");
    entry->control = flags | ring->cycle;
    if (++ring->enqueue == RING_SIZE - 1) {
        __asm__ volatile("" ::: "memory");
        ring->trbs[RING_SIZE - 1].control = TRB_TYPE(6) | 2u | ring->cycle;
        ring->enqueue = 0; ring->cycle ^= 1;
    }
    return (uint32_t)(uintptr_t)entry;
}
static void process_events(void) {
    for (uint32_t guard = 0; guard < RING_SIZE && running; guard++) {
        volatile struct trb *entry = &events[event_index];
        uint32_t flags = entry->control;
        if ((flags & 1u) != event_cycle) break;
        __asm__ volatile("" ::: "memory");
        uint32_t type = (flags >> 10) & 63u, cc = entry->status >> 24;
        uint32_t slot = flags >> 24, dci = (flags >> 16) & 31u;
        uint32_t remaining = entry->status & 0xFFFFFFu;
        if (type == 33 && !entry->hi && entry->lo == command_target) {
            command_cc = cc; command_slot = slot;
        } else if (type == 32 && slot == transfer_slot && dci == 1 && !entry->hi) {
            /* Errors can refer to SETUP or DATA, not only the status TRB. */
            uint32_t start = (uint32_t)(uintptr_t)devices[slot].control.trbs;
            if (entry->lo >= start && entry->lo < start + sizeof(devices[slot].control.trbs)) {
                if (cc != 1 && cc != 13) transfer_cc = cc;
                else if (entry->lo == transfer_target) transfer_cc = 1;
                else if (cc == 13 && remaining <= transfer_size) transfer_actual = transfer_size - remaining;
            }
        } else if (type == 32) {
            for (uint32_t i = 0; i < MAX_ENDPOINTS; i++) {
                struct endpoint *ep = &endpoints[i];
                if (!ep->active || !ep->pending || ep->slot != slot || ep->dci != dci ||
                    entry->hi || entry->lo != ep->target) continue;
                ep->pending = 0;
                if (ep->bulk) {
                    ep->completion = (cc == 1 && !remaining) ? 1 : 2;
                    break;
                }
                if ((cc == 1 || cc == 13) && remaining <= ep->bytes) {
                    ep->errors = 0;
                    if (ep->hub) devices[slot].scan = 1;
                    else usb_hid_report(&ep->hid, ep->report, ep->bytes - remaining);
                } else if (cc != 26 && cc != 27) { /* stopped during detach */
                    ep->recover = 1;
                    dbg_warn_kv("xhci", "endpoint completion", cc);
                }
                break;
            }
        } else if (type == 37) {
            dbg_warn_kv("xhci", "host controller event", cc);
            record_error("host controller event", cc);
            /* Defer the potentially blocking halt to process context. */
            controller_fault = 1;
        }
        if (++event_index == RING_SIZE) { event_index = 0; event_cycle ^= 1; }
    }
    wr64(runtime + 0x18, (uint64_t)(uintptr_t)&events[event_index] | 8u);
}
static int command(uint32_t lo, uint32_t type, uint32_t slot, uint32_t extra) {
    if (!running || controller_fault) return -1;
    command_cc = 0;
    command_target = ring_put(&cmd_ring, lo, 0, 0, TRB_TYPE(type) | (slot << 24) | extra);
    __asm__ volatile("" ::: "memory"); wr(doorbells, 0);
    for (uint32_t i = 0; i < 1000; i++) {
        process_events(); if (command_cc) return command_cc == 1 ? 0 : -1;
        if (!running || !delay_ms(1)) break;
    }
    dbg_warn_kv("xhci", "command timeout type", type);
    record_error("command timeout (TRB type)", type);
    stop_controller(); return -1;
}
static uint32_t *input_ctx(uint32_t index) { return (void *)(input_context + index * context_size); }
static uint32_t *output_ctx(uint32_t slot, uint32_t index) { return (void *)(device_contexts[slot] + index * context_size); }
static int reset_control(uint32_t slot) {
    /* Reset the halted EP0 before reusing a ring after STALL/transaction error. */
    if (command(0, 14, slot, 1u << 16)) return -1;
    ring_init(&devices[slot].control);
    return command((uint32_t)(uintptr_t)devices[slot].control.trbs | 1u, 16, slot, 1u << 16);
}
static uint32_t control_state(uint32_t slot) {
    /* The output context is written by DMA, including immediately before a
     * command completion. Do not reuse a compiler-cached endpoint state. */
    __asm__ volatile("" ::: "memory");
    return *(volatile uint32_t *)output_ctx(slot, 1) & 7u;
}
static int cancel_control(uint32_t slot) {
    /* A NAKing device must not take every keyboard/mouse offline, including
     * when an unrelated USB boot disk times out during discovery. Stop EP0
     * before reusing its ring or the shared descriptor/report buffer. */
    transfer_slot = 0;
    int stopped = command(0, 15, slot, 1u << 16);
    if (!running || controller_fault || (stopped && command_cc != 19)) goto unsafe;
    /* Stop may race a STALL, returning Context State Error (19). The DMA
     * context determines whether reset is needed, not the command result. */
    process_events();
    uint32_t state = control_state(slot);
    if (state == 2) { /* Halted */
        if (command(0, 14, slot, 1u << 16)) goto unsafe;
        process_events();
        state = control_state(slot);
    }
    if (state != 3 && state != 4) goto unsafe; /* Stopped / Error owns no TDs. */
    ring_init(&devices[slot].control);
    if (command((uint32_t)(uintptr_t)devices[slot].control.trbs | 1u,
                16, slot, 1u << 16)) goto unsafe;
    return 0;
unsafe:
    /* Keep DMA buffers reserved if ownership could not be established. */
    record_error("EP0 DMA recovery failed (slot)", slot);
    if (running) stop_controller();
    return -1;
}
static int control_request(uint32_t slot, uint8_t request_type, uint8_t request, uint16_t value,
                           uint16_t index, uint16_t bytes, void *buffer, bool optional) {
    if (!running || controller_fault) return -1;
    struct ring *ring = &devices[slot].control;
    if (bytes && (!buffer || ((uintptr_t)buffer & 0xFFFFu) + bytes > 65536u)) return -1;
    uint32_t direction = request_type & 0x80u;
    uint32_t transfer_type = !bytes ? 0 : direction ? 3 : 2;
    /* Publish SETUP last: an already-running EP0 may prefetch before its
     * doorbell. Withhold the first cycle bit until the whole TD is ready. */
    struct trb *setup = &ring->trbs[ring->enqueue];
    uint32_t setup_flags = TRB_TYPE(2) | (1u << 6) | (transfer_type << 16) | ring->cycle;
    setup->lo = request_type | ((uint32_t)request << 8) | ((uint32_t)value << 16);
    setup->hi = index | ((uint32_t)bytes << 16); setup->status = 8;
    setup->control = setup_flags ^ 1u;
    if (++ring->enqueue == RING_SIZE - 1) {
        ring->trbs[RING_SIZE - 1].control = TRB_TYPE(6) | 2u | ring->cycle;
        ring->enqueue = 0; ring->cycle ^= 1;
    }
    if (bytes) ring_put(ring, (uint32_t)(uintptr_t)buffer, 0, bytes,
                        TRB_TYPE(3) | (1u << 2) | (direction ? 1u << 16 : 0));
    transfer_cc = 0; transfer_actual = bytes; transfer_size = bytes; transfer_slot = slot;
    transfer_target = ring_put(ring, 0, 0, 0,
                               TRB_TYPE(4) | (1u << 5) | ((!bytes || !direction) ? 1u << 16 : 0));
    __asm__ volatile("" ::: "memory"); setup->control = setup_flags;
    __asm__ volatile("" ::: "memory"); wr(doorbells + slot * 4u, 1);
    for (uint32_t i = 0; i < 500; i++) {
        process_events();
        if (transfer_cc) {
            uint32_t cc = transfer_cc; transfer_slot = 0;
            if (cc == 1) return (int)transfer_actual;
            if (!optional) {
                dbg_warn_kv("xhci", "control failed slot", slot);
                dbg_warn_kv("xhci", "control completion", cc);
                dbg_warn_kv("xhci", "control request/value", ((uint32_t)request << 16) | value);
            }
            if (optional) (void)cancel_control(slot);
            else (void)reset_control(slot);
            return -1;
        }
        if (!running || !delay_ms(1)) break;
    }
    dbg_warn("xhci", "control timeout");
    dbg_warn_kv("xhci", "control timeout slot", slot);
    dbg_warn_kv("xhci", "control request/value", ((uint32_t)request << 16) | value);
    transfer_slot = 0;
    /* Recovery confirms DMA ownership before the caller detaches just this
     * device or falls back to boot HID. Halt only if recovery is unsafe. */
    (void)cancel_control(slot);
    return -1;
}
static int control(uint32_t slot, uint8_t request_type, uint8_t request, uint16_t value,
                   uint16_t index, uint16_t bytes, void *buffer) {
    return control_request(slot, request_type, request, value, index, bytes, buffer, false);
}
static int control_optional(uint32_t slot, uint8_t request_type, uint8_t request, uint16_t value,
                            uint16_t index, uint16_t bytes, void *buffer) {
    return control_request(slot, request_type, request, value, index, bytes, buffer, true);
}
static void remove_device(uint32_t slot) {
    if (!slot || !devices[slot].used) return;
#ifdef AG_NATIVE64
    if (bulk_in && bulk_in->slot == slot) bulk_in = bulk_out = NULL;
#endif
    for (uint32_t child = 1; child <= max_slots; child++)
        if (devices[child].used && devices[child].parent == slot) remove_device(child);
    for (uint32_t i = 0; i < MAX_ENDPOINTS; i++) {
        struct endpoint *ep = &endpoints[i];
        if (ep->slot != slot) continue;
        if (ep->active && !ep->hub && !ep->bulk) usb_hid_release(&ep->hid);
        ep->active = 0;
    }
    /* Disable Slot retires outstanding TDs before rings can be reused. */
    if (running && command(0, 10, slot, 0)) { stop_controller(); return; }
    if (running) process_events();
    for (uint32_t i = 0; i < MAX_ENDPOINTS; i++)
        if (endpoints[i].slot == slot) memset(&endpoints[i], 0, sizeof(endpoints[i]));
    dcbaa[slot] = 0;
    if (!devices[slot].parent) root_slot[devices[slot].root] = 0;
    memset(&devices[slot], 0, sizeof(devices[slot]));
    dbg_info_kv("xhci", "device removed slot", slot);
}
static uint32_t interval_code(uint8_t speed, uint8_t interval) {
    if (speed <= 2) {
        /* xHCI 6.2.3.6: floor(log2(8 * bInterval)), in [3, 10].
         * Round down so an arbitrary FS/LS interval is never polled slower
         * than the device requested; 255 ms must not become 256 ms. */
        uint32_t code = 3;
        for (uint32_t period = 2; period <= interval && code < 10; period <<= 1) code++;
        return code;
    }
    return interval > 16 ? 15 : interval - 1;
}
static struct endpoint *new_endpoint(uint32_t slot) {
    for (uint32_t i = 0; i < MAX_ENDPOINTS; i++) if (!endpoints[i].slot) {
        struct endpoint *ep = &endpoints[i];
        memset(ep, 0, sizeof(*ep)); ep->slot = slot;
        ring_init(&ep->ring); return ep;
    }
    return NULL;
}
static int parse_configuration(uint32_t slot, uint32_t total) {
    struct device *dev = &devices[slot];
    uint8_t cls = 0, protocol = 0, subclass = 0, interface = 0;
    uint16_t report_length = 0; int alternate = 0, have_endpoint = 0;
    struct endpoint *last = NULL;
    for (uint32_t offset = 0; offset + 2 <= total;) {
        uint8_t size = descriptors[offset], type = descriptors[offset + 1];
        if (size < 2 || size > total - offset) return -1;
        uint8_t *d = descriptors + offset;
        if (type == 4 && size >= 9) {
            interface = d[2]; alternate = d[3]; cls = d[5]; subclass = d[6]; protocol = d[7];
            report_length = 0; have_endpoint = 0; last = NULL;
            if (cls == 9 && !alternate) dev->hub_multi = protocol == 2;
        } else if (type == 0x21 && size >= 9 && cls == 3 && !alternate) {
            for (uint32_t j = 0; j < d[5] && 6u + j * 3u + 3u <= size; j++)
                if (d[6 + j * 3] == 0x22) report_length = d[7 + j * 3] | (uint16_t)d[8 + j * 3] << 8;
#ifdef AG_NATIVE64
        } else if (type == 5 && size >= 7 && !alternate && cls == 8 && subclass == 6 &&
                   protocol == 0x50 && (d[3] & 3u) == 2) {
            uint16_t mps = d[4] | (uint16_t)d[5] << 8;
            if (!(d[2] & 15) || !mps || mps > 1024) return -1;
            struct endpoint *ep = new_endpoint(slot);
            if (!ep) return -1;
            ep->dci = (d[2] & 15u) * 2 + (d[2] >> 7);
            for (unsigned i = 0; i < MAX_ENDPOINTS; i++)
                if (&endpoints[i] != ep && endpoints[i].slot == slot && endpoints[i].dci == ep->dci) return -1;
            ep->interface = interface;
            ep->bulk = 1;
            ep->bytes = ep->mps = mps;
            last = NULL; /* Single burst, no streams. */
#endif
        } else if (type == 5 && size >= 7 && !alternate && !have_endpoint &&
                   (cls == 3 || cls == 9) && (d[2] & 0x80u) && (d[3] & 3u) == 3) {
            uint32_t mps = (d[4] | (uint16_t)d[5] << 8) & 0x7FFu;
            if (!(d[2] & 15u) || !mps || !d[6] || mps > USB_HID_MAX_REPORT_BYTES) return -1;
            struct endpoint *ep = new_endpoint(slot); if (!ep) return -1;
            ep->dci = (d[2] & 15u) * 2u + 1u;
            for (uint32_t i = 0; i < MAX_ENDPOINTS; i++)
                if (&endpoints[i] != ep && endpoints[i].slot == slot && endpoints[i].dci == ep->dci) return -1;
            ep->mps = mps; ep->bytes = mps; ep->esit = mps;
            ep->interval = interval_code(dev->kind, d[6]);
            ep->interface = interface; ep->protocol = subclass == 1 ? protocol : 0;
            ep->report_descriptor = report_length; ep->hub = cls == 9;
            ep->burst = dev->kind == 3 ? (d[5] >> 3) & 3u : 0;
            if (ep->burst == 3) return -1;
            ep->esit *= ep->burst + 1u;
            last = ep; have_endpoint = 1;
        } else if (type == 0x30 && size >= 6 && last && dev->kind >= 4) {
            last->burst = d[2];
            last->esit = d[4] | (uint16_t)d[5] << 8;
            if (last->burst > 15 || d[3] || !last->esit ||
                last->esit > last->mps * (last->burst + 1u)) return -1;
        }
        offset += size;
    }
    return 0;
}
static int hub_request(uint32_t slot, uint8_t request, uint16_t value, uint16_t port) {
    return control(slot, 0x23, request, value, port, 0, NULL);
}
static int setup_hub(uint32_t slot) {
    struct device *dev = &devices[slot];
    dev->hub_ss = dev->kind >= 4;
    int n = control(slot, 0xA0, 6, (dev->hub_ss ? 0x2A : 0x29) << 8, 0, 7, hub_status);
    if (n < 7 || !hub_status[2] || hub_status[2] > 15) return -1;
    dev->hub_ports = hub_status[2];
    dev->tt_time = (hub_status[3] >> 5) & 3u;
    uint32_t power_delay = hub_status[5] * 2u + 20u;
    if (dev->hub_ss && control(slot, 0x20, 12, dev->depth, 0, 0, NULL) < 0) return -1;
    for (uint32_t port = 1; port <= dev->hub_ports; port++)
        if (hub_request(slot, 3, 8, port) < 0) return -1;
    if (!delay_ms(power_delay)) return -1;
    dev->scan = 1;
    dbg_info_kv("xhci", "hub ports", dev->hub_ports);
    return 0;
}
static bool setup_hid_endpoint(struct endpoint *ep) {
    uint32_t slot = ep->slot;
    if (!usb_hid_configure(&ep->hid, ep->protocol, ep->interface, ep->report_descriptor,
                           sizeof(ep->report), slot, control_optional, hid_descriptor)) return false;
    if (ep->bytes < ep->hid.report_bytes) ep->bytes = ep->hid.report_bytes;
    return running;
}
static uint32_t enumerate_device(uint32_t root, uint32_t parent, uint32_t parent_port,
                                 uint32_t speed, uint32_t kind) {
    uint32_t slot_type = port_slot_type[root];
    if (parent && devices[parent].depth >= 5) return 0;
    if (command(0, 9, 0, slot_type << 16) || !command_slot || command_slot > max_slots) return 0;
    uint32_t slot = command_slot;
    int unsupported_class = 0;
    const char *stage = "address device";
    struct device *dev = &devices[slot];
    memset(dev, 0, sizeof(*dev)); dev->used = 1; dev->root = root;
    dev->parent = parent; dev->parent_port = parent_port; dev->speed = speed; dev->kind = kind;
    if (parent) {
        struct device *hub = &devices[parent];
        dev->depth = hub->depth + 1u;
        dev->route = hub->route | (parent_port << ((dev->depth - 1u) * 4u));
        if (kind <= 2) {
            if (hub->kind == 3) { dev->tt_hub = parent; dev->tt_port = parent_port; }
            else { dev->tt_hub = hub->tt_hub; dev->tt_port = hub->tt_port; }
        }
    }
    ring_init(&dev->control);
    memset(device_contexts[slot], 0, sizeof(device_contexts[slot]));
    dcbaa[slot] = (uint32_t)(uintptr_t)device_contexts[slot];
    uint32_t mps = kind >= 4 ? 512 : kind == 3 ? 64 : 8;
    memset(input_context, 0, sizeof(input_context)); input_ctx(0)[1] = 3;
    input_ctx(1)[0] = dev->route | (speed << 20) | (1u << 27);
    input_ctx(1)[1] = (root + 1u) << 16;
    input_ctx(1)[2] = dev->tt_hub | ((uint32_t)dev->tt_port << 8);
    if (dev->tt_hub && devices[dev->tt_hub].hub_multi) input_ctx(1)[0] |= 1u << 25;
    input_ctx(2)[1] = (3u << 1) | (4u << 3) | (mps << 16);
    input_ctx(2)[2] = (uint32_t)(uintptr_t)dev->control.trbs | 1u; input_ctx(2)[4] = 8;
    if (command((uint32_t)(uintptr_t)input_context, 11, slot, 0)) goto fail;
    stage = "device descriptor";
    if (control(slot, 0x80, 6, 0x100, 0, 8, descriptors) != 8 || descriptors[1] != 1) goto fail;
    if (kind >= 4 && descriptors[7] != 9) goto fail;
    uint32_t actual_mps = kind >= 4 ? 512u : descriptors[7];
    if ((kind == 2 && actual_mps != 8) || (kind == 3 && actual_mps != 64) ||
        (actual_mps != 8 && actual_mps != 16 && actual_mps != 32 && actual_mps != 64 && actual_mps != 512)) goto fail;
    if (actual_mps != mps) {
        memset(input_context, 0, sizeof(input_context)); input_ctx(0)[1] = 2;
        memcpy(input_ctx(2), output_ctx(slot, 1), context_size);
        input_ctx(2)[1] = (input_ctx(2)[1] & 0xFFFFu) | (actual_mps << 16);
        if (command((uint32_t)(uintptr_t)input_context, 13, slot, 0)) goto fail;
    }
    if (control(slot, 0x80, 6, 0x100, 0, 18, descriptors) != 18 || !descriptors[17]) goto fail;
    /* Read the first configuration. Unsupported classes are left unclaimed. */
    stage = "configuration descriptor";
    if (control(slot, 0x80, 6, 0x200, 0, 9, descriptors) != 9 || descriptors[1] != 2) goto fail;
    uint32_t total = descriptors[2] | ((uint32_t)descriptors[3] << 8);
    if (total < 9 || total > sizeof(descriptors)) goto fail;
    if (control(slot, 0x80, 6, 0x200, 0, total, descriptors) != (int)total) goto fail;
    uint8_t configuration = descriptors[5];
    if (!configuration || parse_configuration(slot, total)) goto fail;
    uint32_t candidates = 0;
    for (uint32_t i = 0; i < MAX_ENDPOINTS; i++) if (endpoints[i].slot == slot) candidates++;
    if (!candidates) { unsupported_class = 1; goto fail; }
    stage = "set configuration";
    if (control(slot, 0, 9, configuration, 0, 0, NULL) < 0) goto fail;
    uint32_t count = 0, max_dci = 1;
    for (uint32_t i = 0; i < MAX_ENDPOINTS && running; i++) {
        struct endpoint *ep = &endpoints[i]; if (ep->slot != slot) continue;
        if (ep->hub) {
            stage = "hub setup";
            if (setup_hub(slot)) goto fail;
        } else if (!ep->bulk) {
            stage = "HID setup";
            if (!setup_hid_endpoint(ep)) { ep->slot = 0; continue; }
        }
        ep->active = 1; count++;
        if (max_dci < ep->dci) max_dci = ep->dci;
    }
    if (!count || !running) goto fail;
    memset(input_context, 0, sizeof(input_context)); input_ctx(0)[1] = 1;
    memcpy(input_ctx(1), output_ctx(slot, 0), context_size);
    input_ctx(1)[0] = (input_ctx(1)[0] & ~(31u << 27)) | (max_dci << 27);
    if (dev->hub_ports) {
        input_ctx(1)[0] |= (1u << 26) | (dev->hub_multi ? 1u << 25 : 0);
        input_ctx(1)[1] |= (uint32_t)dev->hub_ports << 24;
        input_ctx(1)[2] |= (uint32_t)dev->tt_time << 16;
    }
    for (uint32_t i = 0; i < MAX_ENDPOINTS; i++) {
        struct endpoint *ep = &endpoints[i]; if (ep->slot != slot || !ep->active) continue;
        input_ctx(0)[1] |= 1u << ep->dci;
        uint32_t *ctx = input_ctx(ep->dci + 1u);
        ctx[0] = (uint32_t)ep->interval << 16 | (uint32_t)ep->mult << 8;
        uint32_t type = ep->bulk ? ((ep->dci & 1) ? 6u : 2u) : 7u;
        ctx[1] = (3u << 1) | (type << 3) | ((uint32_t)ep->burst << 8) | ((uint32_t)ep->mps << 16);
        ctx[2] = (uint32_t)(uintptr_t)ep->ring.trbs | 1u;
        ctx[4] = ep->bytes | ((uint32_t)ep->esit << 16);
    }
    stage = "configure endpoints";
    if (command((uint32_t)(uintptr_t)input_context, 12, slot, 0)) goto fail;
    for (uint32_t i = 0; i < MAX_ENDPOINTS; i++) if (endpoints[i].slot == slot && endpoints[i].active) {
        if (endpoints[i].hid.has_keyboard) dbg_info("xhci", "keyboard ready");
        if (endpoints[i].hid.has_mouse) dbg_info("xhci", "mouse ready");
    }
    dbg_info_kv("xhci", "device ready slot", slot);
    return slot;
fail:
    if (unsupported_class) dbg_info("xhci", "device class not claimed");
    else {
        dbg_warn_kv("xhci", "enumeration failed slot", slot);
        dbg_warn("xhci", stage);
    }
    (void)stage;
    remove_device(slot); return unsupported_class ? 0xFFFFFFFFu : 0;
}
/* Preserve only ordinary read/write fields. In particular, replaying PED
 * disables the port and replaying a change bit acknowledges an event. */
static uint32_t port_neutral(uint32_t status) {
    return status & ((3u << 14) | (7u << 25) | PORT_PP);
}
static bool power_root_ports(void) {
    uint32_t changed = 0;
    if (!port_power_control) return true;
    /* Power is independent of CCS: an unpowered real root port may never
     * report a connected device. Power every port before testing CCS. */
    for (uint32_t port = 0; port < max_ports; port++) {
        uintptr_t reg = op + 0x400u + port * 16u;
        uint32_t ps = rd(reg);
        if (ps & PORT_PP) continue;
        wr(reg, port_neutral(ps) | PORT_PP);
        changed++;
        root_seen[port] = 0;
        dbg_info_kv("xhci", "powering root port", port + 1u);
    }
    /* xHCI 5.4.8: allow at least 20 ms after asserting PP before changing
     * port state. All ports settle together, including currently empty ones. */
    return !changed || delay_ms(20);
}
static bool port_needs_warm_reset(uint32_t port, uint32_t status) {
    uint32_t link = (status >> 5) & 15u;
    return port_major[port] >= 3 && (link == 6 || link == 10); /* Inactive / Compliance */
}
static bool debounce_port(uint32_t port) {
    uintptr_t reg = op + 0x400u + port * 16u;
    uint32_t stable = 0;
    /* Require a continuously connected, unchanged 100 ms interval, with a
     * deadline so a bouncing cable cannot block the input reader forever. */
    for (uint32_t waited = 0; waited < 1000; waited += 10) {
        uint32_t ps = rd(reg);
        if (!(ps & PORT_PP) || (ps & (1u << 3))) return false;
        if (!(ps & PORT_CCS) || (ps & PORT_CSC)) stable = 0;
        if (ps & PORT_CSC) wr(reg, port_neutral(ps) | PORT_CSC);
        if (!(ps & PORT_CCS)) return false;
        if (!delay_ms(10)) return false;
        stable += 10;
        ps = rd(reg);
        if (stable >= 100 && (ps & PORT_CCS) && !(ps & PORT_CSC)) return true;
    }
    return false;
}
static bool reset_port(uint32_t port) {
    uintptr_t reg = op + 0x400u + port * 16u;
    uint32_t ps = rd(reg);
    bool warm = port_needs_warm_reset(port, ps);
    if (!warm && !debounce_port(port)) return false;
    ps = rd(reg);
    dbg_info_kv("xhci", "reset root port", port + 1u);
    dbg_info_kv("xhci", "port status before reset", ps);
    /* PR is USB2 bus reset / USB3 hot reset; a USB3 link already in Error
     * needs WPR to restart link training, even if CCS has dropped. */
    wr(reg, port_neutral(ps) | (ps & PORT_CHANGES) | (warm ? PORT_WPR : PORT_PR));
    if (!wait_bits(reg, PORT_PR | PORT_WPR, 0, 500) ||
        !wait_bits(reg, PORT_CCS | PORT_PED, PORT_CCS | PORT_PED, 500)) {
        dbg_warn_kv("xhci", "reset failed root port", port + 1u);
        dbg_warn_kv("xhci", "port status after reset", rd(reg));
        return false;
    }
    return delay_ms(10);
}
static uint32_t speed_id(uint32_t root, uint32_t kind) {
    for (uint32_t i = 1; i < 16; i++) if (port_speeds[root][i] == kind) return i;
    return 0;
}
static void scan_hub(uint32_t slot) {
    struct device *hub = &devices[slot]; hub->scan = 0;
    if (hub->failed) return;
    for (uint32_t port = 1; port <= hub->hub_ports && running; port++) {
        int n = control(slot, 0xA3, 0, 0, port, 4, hub_status);
        if (n != 4) { hub->failed = 1; return; }
        uint32_t status = hub_status[0] | (uint32_t)hub_status[1] << 8;
        uint32_t changes = hub_status[2] | (uint32_t)hub_status[3] << 8;
        uint32_t child = 0;
        for (uint32_t s = 1; s <= max_slots; s++)
            if (devices[s].used && devices[s].parent == slot && devices[s].parent_port == port) { child = s; break; }
        if (child && (!(status & 1u) || (changes & 1u))) { remove_device(child); child = 0; }
        static const uint8_t ss_change_features[] = {16, 17, 18, 19, 20, 29, 25, 26};
        for (uint32_t bit = 0; bit < (hub->hub_ss ? 8u : 5u); bit++)
            if (changes & (1u << bit)) (void)hub_request(slot, 1, hub->hub_ss ? ss_change_features[bit] : 16 + bit, port);
        if (!(status & 1u) || child || hub->depth >= 5) continue;
        if (!delay_ms(100) || hub_request(slot, 3, 4, port) < 0) continue;
        int reset = 0;
        for (uint32_t wait = 0; wait < 100; wait++) {
            if (!delay_ms(10) || control(slot, 0xA3, 0, 0, port, 4, hub_status) != 4) break;
            status = hub_status[0] | (uint32_t)hub_status[1] << 8;
            if (!(status & 1u)) break;
            if (!(status & 16u) && (status & 2u)) { reset = 1; break; }
        }
        if (!reset) continue;
        (void)hub_request(slot, 1, 20, port);
        if (!delay_ms(10)) continue;
        uint32_t kind = hub->hub_ss ? 4 : status & (1u << 9) ? 2 : status & (1u << 10) ? 3 : 1;
        uint32_t speed = speed_id(hub->root, kind);
        if (speed) (void)enumerate_device(hub->root, slot, port, speed, kind);
    }
}
static void scan_ports(void) {
    if (!power_root_ports()) { stop_controller(); return; }
    for (uint32_t port = 0; port < max_ports && running; port++) {
        uintptr_t reg = op + 0x400u + port * 16u;
        uint32_t ps = rd(reg), slot = root_slot[port];
        bool warm = port_needs_warm_reset(port, ps);
        if (slot && (!(ps & PORT_CCS) || (ps & PORT_CSC))) { remove_device(slot); slot = 0; root_seen[port] = 0; }
        if (!(ps & PORT_CCS) && !warm) root_seen[port] = 0;
        if (root_seen[port] == 1 && !slot && (int32_t)(elapsed_ms - root_retry[port]) >= 0) root_seen[port] = 0;
        if (((ps & PORT_CCS) || warm) && !slot && !root_seen[port]) {
            root_seen[port] = 1;
            root_retry[port] = elapsed_ms + 5000;
            if (!reset_port(port)) continue;
            uint32_t speed = (rd(reg) >> 10) & 15u;
            uint32_t kind = port_speeds[port][speed];
            if (kind) {
                uint32_t found = enumerate_device(port, 0, 0, speed, kind);
                if (found == 0xFFFFFFFFu) root_seen[port] = 2; /* Retry only after reconnect. */
                else root_slot[port] = found;
            }
        }
        ps = rd(reg);
        wr(reg, port_neutral(ps) | (ps & PORT_CHANGES));
    }
    /* Newly discovered hubs can add more hubs; bounded by depth and slots. */
    for (uint32_t pass = 0; pass < 6 && running; pass++)
        for (uint32_t slot = 1; slot <= max_slots && running; slot++)
            if (devices[slot].used && devices[slot].hub_ports && devices[slot].scan) scan_hub(slot);
}
static void service_endpoints(void) {
    for (uint32_t i = 0; i < MAX_ENDPOINTS && running && !controller_fault; i++) {
        struct endpoint *ep = &endpoints[i];
        if (!ep->active || ep->bulk || ep->pending || ep->recover) continue;
        ep->pending = 1;
        ep->target = ring_put(&ep->ring, (uint32_t)(uintptr_t)ep->report, 0, ep->bytes,
                              TRB_TYPE(1) | (1u << 5) | (1u << 2));
        __asm__ volatile("" ::: "memory"); wr(doorbells + ep->slot * 4u, ep->dci);
    }
}
static void recover_endpoints(void) {
    for (uint32_t i = 0; i < MAX_ENDPOINTS && running; i++) {
        struct endpoint *ep = &endpoints[i];
        if (!ep->active || !ep->recover) continue;
        if (!ep->hub) usb_hid_release(&ep->hid);
        if (++ep->errors > 3) { ep->active = 0; dbg_warn("xhci", "endpoint disabled after errors"); continue; }
        if (command(0, 14, ep->slot, (uint32_t)ep->dci << 16) ||
            control(ep->slot, 2, 1, 0, 0x80u | ep->dci / 2u, 0, NULL) < 0) { ep->active = 0; continue; }
        ring_init(&ep->ring);
        if (command((uint32_t)(uintptr_t)ep->ring.trbs | 1u, 16, ep->slot, (uint32_t)ep->dci << 16)) {
            ep->active = 0; continue;
        }
        ep->pending = 0; ep->recover = 0;
    }
}
static void service_keyboard_leds(void) {
    uint8_t leds = keyboard_get_leds();
    for (uint32_t i = 0; i < MAX_ENDPOINTS && running; i++) {
        struct endpoint *ep = &endpoints[i];
        if (!ep->active || ep->hub || !ep->hid.has_keyboard || ep->leds_disabled ||
            (ep->leds_synced && ep->leds == leds)) continue;
        int sent = usb_hid_set_leds(&ep->hid, leds, ep->interface, ep->slot,
                                    control_optional, led_report);
        if (sent < 0) {
            ep->leds_disabled = 1;
            dbg_warn("xhci", "keyboard LED output unavailable");
        } else if (sent) dbg_info_kv("xhci", "keyboard LEDs", leds);
        ep->leds = leds; ep->leds_synced = 1;
    }
}
void xhci_tick(uint32_t ms) {
    elapsed_ms += ms;
    if (!running || busy || controller_fault) return;
    busy = 1;
    /* Only bounded event handling/submission in interrupt context. */
    process_events();
    for (uint32_t i = 0; i < MAX_ENDPOINTS; i++)
        if (endpoints[i].active && !endpoints[i].hub && !endpoints[i].bulk) usb_hid_tick(&endpoints[i].hid, ms);
    service_endpoints();
    busy = 0;
}
void xhci_poll(void) {
    if (!running || busy) return;
    busy = 1;
    if (controller_fault || (rd(op + 4u) & 5u)) {
        record_error("controller halted or host system error (USBSTS)", rd(op + 4u));
        stop_controller();
    }
    if (running) {
        process_events(); recover_endpoints();
        /* Topology work only in process context, never in timer IRQs. */
        if ((int32_t)(elapsed_ms - next_scan) >= 0) {
            next_scan = elapsed_ms + 100;
            scan_ports();
        }
        service_endpoints();
        service_keyboard_leds();
    }
    busy = 0;
}
void xhci_input_status(struct usb_input_status *status) {
    if (!status) return;
    status->uhci = status->ohci = status->ehci = 0;
    status->xhci = !!running;
    status->running = running;
    status->error = input_error;
    status->error_detail = input_error_detail;
    status->pci_id = controller_pci_id;
    status->mmio_low = mmio_low;
    status->mmio_high = mmio_high;
    status->keyboards = status->mice = 0;
    if (!running) return;
    for (uint32_t i = 0; i < MAX_ENDPOINTS; i++) {
        struct endpoint *ep = &endpoints[i];
        if (!ep->active || ep->hub) continue;
        if (ep->hid.has_keyboard) status->keyboards++;
        if (ep->hid.has_mouse) status->mice++;
    }
}
static bool legacy_handoff(uintptr_t address, uint32_t value) {
    const uint32_t bios_owned = 1u << 16, os_owned = 1u << 24;
    wr(address, value | os_owned);
    if (!wait_bits(address, bios_owned, 0, 2500)) {
        if (input_error) return false; /* A missing timer is not a BIOS timeout. */
        value = rd(address);
        if (value == 0xFFFFFFFFu) {
            record_error("legacy handoff MMIO unavailable", value);
            return false;
        }
        /* Some firmware never acknowledges OS ownership. Match the bounded
         * takeover used by Linux pci-quirks.c, keeping OS ownership asserted. */
        dbg_warn("xhci", "BIOS handoff timeout; forcing OS ownership");
        wr(address, (value | os_owned) & ~bios_owned);
        if (!wait_bits(address, bios_owned | os_owned, os_owned, 100)) {
            record_error("BIOS ownership handoff failed", rd(address));
            return false;
        }
    }
    value = rd(address + 4u);
    if (value == 0xFFFFFFFFu) {
        record_error("legacy control MMIO unavailable", value);
        return false;
    }
    /* USBLEGCTLSTS: preserve RsvdP fields, disable SMI enables, acknowledge
     * only the three RW1C event bits. Bits 21:28 must be written as zero. */
    wr(address + 4u, (value & ((7u << 1) | (255u << 5) | (7u << 17))) | (7u << 29));
    return true;
}
void xhci_init(void) {
    running = 0; busy = 1; controller_fault = 0;
    input_error = NULL; input_error_detail = controller_pci_id = mmio_low = mmio_high = 0;
    pci_init();
    struct pci_device *dev = pci_find_class_progif(0x0C, 3, 0x30);
    if (!dev) { record_error("no xHCI PCI controller", 0); busy = 0; return; }
    uint32_t bar = dev->bar[0];
    controller_pci_id = ((uint32_t)dev->device_id << 16) | dev->vendor_id;
    mmio_low = bar & ~15u;
    mmio_high = (bar & 6u) == 4u ? dev->bar[1] : 0;
    if ((bar & 1u) || ((bar & 6u) != 0 && (bar & 6u) != 4u)) {
        record_error("invalid PCI MMIO BAR", bar); goto unsupported;
    }
    if (mmio_high) { record_error("MMIO above 4 GiB unsupported", mmio_high); goto unsupported; }
    cap = bar & ~15u; pci_enable_device(dev);
    dbg_info_kv("xhci", "PCI vendor", dev->vendor_id);
    dbg_info_kv("xhci", "PCI device", dev->device_id);
    dbg_info_kv("xhci", "MMIO base", cap);
    if (!map_mmio(cap, 0x10000u)) {
        record_error("MMIO mapping outside address range", cap); goto unsupported;
    }
    uint32_t hcc = rd(cap + 0x10u), hcs1 = rd(cap + 4u), hcs2 = rd(cap + 8u);
    uint32_t caplength = rd(cap) & 255u;
    uint32_t db = rd(cap + 0x14u) & ~3u, rt = rd(cap + 0x18u) & ~31u;
    if (caplength < 0x20u || hcs1 == 0xFFFFFFFFu || db > 0x100000u || rt > 0x100000u) {
        record_error("invalid MMIO capability registers", rd(cap)); goto unsupported;
    }
    op = cap + caplength; runtime = cap + rt + 0x20u; doorbells = cap + db;
    if (op < cap || runtime < cap || doorbells < cap || !map_mmio(op, 0x2000) ||
        !map_mmio(runtime, 0x40) || !map_mmio(doorbells, (MAX_SLOTS + 1) * 4u)) {
        record_error("MMIO register mapping outside address range", cap); goto unsupported;
    }
    context_size = hcc & 4u ? 64u : 32u;
    port_power_control = !!(hcc & (1u << 3));
    max_slots = hcs1 & 255u; if (max_slots > MAX_SLOTS) max_slots = MAX_SLOTS;
    max_ports = hcs1 >> 24;
    dbg_info_kv("xhci", "root ports", max_ports);
    dbg_info_kv("xhci", "per-port power control", port_power_control);
    uint32_t scratch = ((hcs2 >> 27) & 31u) | (((hcs2 >> 21) & 31u) << 5);
    dbg_info_kv("xhci", "scratchpad pages", scratch);
    if (!max_slots || !max_ports) { record_error("no device slots or root ports", hcs1); goto unsupported; }
    if (scratch > MAX_SCRATCH) { record_error("too many scratchpad pages", scratch); goto unsupported; }
    memset(port_major, 0, sizeof(port_major));
    memset(port_slot_type, 0, sizeof(port_slot_type));
    memset(port_speeds, 0, sizeof(port_speeds));
    for (uint32_t port = 0; port < max_ports; port++) {
        port_major[port] = 2;
        for (uint32_t s = 1; s < 5; s++) port_speeds[port][s] = s;
    }
    uint32_t ext = (hcc >> 16) * 4u;
    for (uint32_t hops = 0; ext && hops < 64; hops++) {
        if (ext > 0xFFF0u) { record_error("extended capability outside mapped MMIO", ext); goto unsupported; }
        uint32_t value = rd(cap + ext), id = value & 255u;
        if (value == 0xFFFFFFFFu) { record_error("extended capability MMIO unavailable", ext); goto unsupported; }
        if (id == 1) {
            if (!legacy_handoff(cap + ext, value)) goto unsupported;
        } else if (id == 2) {
            uint32_t ports = rd(cap + ext + 8u), start = ports & 255u, count = (ports >> 8) & 255u;
            uint32_t major = value >> 24, psi = ports >> 28;
            if (!start || start - 1u + count > max_ports || ext + 16u + psi * 4u > 0x10000u) {
                record_error("invalid supported protocol capability", ext); goto unsupported;
            }
            for (uint32_t p = start - 1u; p < start - 1u + count; p++) {
                port_major[p] = major; port_slot_type[p] = rd(cap + ext + 12u) & 31u;
                memset(port_speeds[p], 0, 16);
                if (!psi) {
                    if (major == 2) { port_speeds[p][1] = 1; port_speeds[p][2] = 2; port_speeds[p][3] = 3; }
                    else if (major == 3) port_speeds[p][4] = 4;
                }
                for (uint32_t j = 0; j < psi; j++) {
                    uint32_t v = rd(cap + ext + 16u + j * 4u), speed = v & 15u;
                    uint32_t exponent = (v >> 4) & 3u, mantissa = v >> 16;
                    if (!speed || !mantissa) continue;
                    uint64_t rate = mantissa;
                    while (exponent--) rate *= 1000u;
                    port_speeds[p][speed] = rate <= 1500000u ? 2 : rate <= 12000000u ? 1 : rate <= 480000000u ? 3 : 4;
                }
            }
        }
        uint32_t next = ((value >> 8) & 255u) * 4u;
        if (!next) break;
        ext += next;
    }
    /* Claim firmware ownership before waiting for readiness. Until CNR clears
     * only capability/legacy registers and USBSTS may be accessed. */
    if (!wait_bits(op + 4u, STS_CNR, 0, 1000)) {
        record_error("controller not ready before reset (USBSTS)", rd(op + 4u)); goto unsupported;
    }
    if (!(rd(op + 8u) & 1u)) { record_error("4 KiB DMA pages unsupported", rd(op + 8u)); goto unsupported; }
    wr(op, rd(op) & ~1u);
    if (!wait_bits(op + 4u, 1u, 1u, 500)) {
        record_error("controller halt timeout (USBSTS)", rd(op + 4u)); goto unsupported;
    }
    wr(op, 2u);
    /* Intel hosts require 1 ms after HCRST before any HC register access.
     * The subsequent CNR handshake alone does not provide that quiet time. */
    if (!delay_ms(1)) goto unsupported;
    if (!wait_bits(op, 2u, 0, 1000)) {
        record_error("controller reset timeout (USBCMD)", rd(op)); goto unsupported;
    }
    if (!wait_bits(op + 4u, STS_CNR, 0, 1000)) {
        record_error("controller not ready after reset (USBSTS)", rd(op + 4u)); goto unsupported;
    }
    ring_init(&cmd_ring); memset(devices, 0, sizeof(devices)); memset(endpoints, 0, sizeof(endpoints));
    memset((void *)events, 0, sizeof(events)); event_index = 0; event_cycle = 1;
    memset(dcbaa, 0, sizeof(dcbaa)); memset(root_slot, 0, sizeof(root_slot)); memset(root_seen, 0, sizeof(root_seen));
    memset(scratch_pages, 0, sizeof(scratch_pages));
    memset(scratch_addresses, 0, sizeof(scratch_addresses));
    for (uint32_t i = 0; i < scratch; i++) scratch_addresses[i] = (uint32_t)(uintptr_t)scratch_pages[i];
    if (scratch) dcbaa[0] = (uint32_t)(uintptr_t)scratch_addresses;
    erst.address = (uint32_t)(uintptr_t)events; erst.size = RING_SIZE; erst.reserved = 0;
    wr(runtime, 0); wr(runtime + 8u, 1);
    wr64(runtime + 0x10u, (uint32_t)(uintptr_t)&erst);
    wr64(runtime + 0x18u, (uint32_t)(uintptr_t)events);
    wr64(op + 0x30u, (uint32_t)(uintptr_t)dcbaa);
    wr64(op + 0x18u, (uint32_t)(uintptr_t)cmd_ring.trbs | 1u);
    wr(op + 0x38u, max_slots); wr(op, 1u);
    if (!wait_bits(op + 4u, 1u, 0, 500)) {
        record_error("controller start timeout (USBSTS)", rd(op + 4u)); goto unsupported;
    }
    running = 1; elapsed_ms = 0; next_scan = 100;
    dbg_info("xhci", "controller running");
    for (uint32_t port = 0; port < max_ports; port++) {
        dbg_info_kv("xhci", "root port", port + 1u);
        dbg_info_kv("xhci", "initial port status", rd(op + 0x400u + port * 16u));
    }
    scan_ports(); service_endpoints(); service_keyboard_leds(); busy = 0; return;
unsupported:
    dbg_warn("xhci", "unsupported controller configuration or initialization timeout");
    busy = 0;
}

#ifdef AG_NATIVE64
/* Mass Storage Bulk-Only Transport. LUN 0, bounded single-TRB transfers.
 * Keep the bounce page pinned even on timeout. Never reconnect a mounted
 * volume to a different device after detach or a transport failure. */
#include <disk.h>
#include <usb_root.h>
static _Alignas(4096) uint8_t bot_page[4096];
static uint32_t bot_tag, bot_first, bot_last;
static bool bot_dirty, bot_failed;
static bool bulk_transfer(struct endpoint *ep, unsigned size) {
    ep->pending = 1;
    ep->completion = 0;
    ep->target = ring_put(&ep->ring, (uintptr_t)bot_page, 0, size, TRB_TYPE(1) | 32 | 4);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    wr(doorbells + ep->slot * 4, ep->dci);
    for (unsigned i = 0; i < 2000000 && running && !controller_fault; i++) {
        process_events();
        if (!ep->pending && ep->completion == 1) return true;
        if (!ep->pending) break;
        __asm__ volatile("pause");
    }
    return false;
}
static bool scsi(uint8_t op_code, uint32_t lba, void *buf, uint32_t size, bool write) {
    if (!running || busy || bot_failed || !bulk_in || !bulk_out || size > sizeof(bot_page)) return false;
    struct __attribute__((packed)) {
        uint32_t magic, tag, size;
        uint8_t flags, lun, length, cdb[16];
    } cbw = {0x43425355, ++bot_tag, size, write ? 0 : 128, 0, op_code == 3 ? 6 : 10, {op_code}};
    uint32_t address = __builtin_bswap32(lba);
    memcpy(cbw.cdb + 2, &address, 4);
    if (op_code == 3) cbw.cdb[4] = size;
    if (op_code == 0x28 || op_code == 0x2a) cbw.cdb[8] = size / 512;
    busy = 1;
    memcpy(bot_page, &cbw, sizeof(cbw));
    bool ok = bulk_transfer(bulk_out, sizeof(cbw));
    if (ok && size) {
        if (write) memcpy(bot_page, buf, size);
        ok = bulk_transfer(write ? bulk_out : bulk_in, size);
        if (ok && !write) memcpy(buf, bot_page, size);
    }
    uint32_t csw[3];
    if (ok) ok = bulk_transfer(bulk_in, 13);
    memcpy(csw, bot_page, sizeof(csw));
    busy = 0;
    if (!ok || csw[0] != 0x53425355 || csw[1] != bot_tag || bot_page[12] > 1) bot_failed = true;
    return !bot_failed && !csw[2] && !bot_page[12];
}
static bool bot_read(uint32_t lba, void *data, uint32_t count) {
    return scsi(0x28, lba, data, count * 512, false);
}
bool usb_disk_init(void) {
    if (bulk_in) return true;
    /* Select a labelled raw, MBR or GPT ext2 volume. The ESP can share
     * its USB device with the root. The filesystem validates the superblock. */
    for (unsigned i = 0; i < MAX_ENDPOINTS; i++) {
        struct endpoint *in = &endpoints[i];
        if (!in->active || !in->bulk || !(in->dci & 1)) continue;
        for (unsigned j = 0; j < MAX_ENDPOINTS; j++) {
            struct endpoint *out = &endpoints[j];
            if (!out->active || !out->bulk || (out->dci & 1) || in->slot != out->slot ||
                in->interface != out->interface) continue;
            bulk_in = in; bulk_out = out;
            uint32_t capacity[2];
            uint8_t data[512];
            if (!scsi(0x25, 0, capacity, 8, false)) {
                if (!scsi(3, 0, data, 18, false) || !scsi(0x25, 0, capacity, 8, false)) continue;
            }
            bot_last = __builtin_bswap32(capacity[0]);
            struct usb_root_range root;
            if (__builtin_bswap32(capacity[1]) == 512 && bot_last >= 3 &&
                usb_root_find(bot_read, bot_last, &root)) {
                bot_first = root.first;
                bot_last = root.count - 1;
                dbg_info_kv("xhci", "USB root partition LBA", bot_first);
                return true;
            }
        }
    }
    bulk_in = bulk_out = NULL;
    return false;
}
bool usb_disk_io(uint32_t lba, void *buf, uint32_t n, bool write) {
    if (!buf || !n || n > 8 || lba > bot_last || n - 1 > bot_last - lba) return false;
    if (!scsi(write ? 0x2a : 0x28, bot_first + lba, buf, n * 512, write)) return false;
    if (write) bot_dirty = true;
    return true;
}
bool usb_disk_sync(void) {
    if (bot_dirty && !scsi(0x35, 0, NULL, 0, true)) return false;
    bot_dirty = false;
    return !bot_failed && bulk_in;
}
#endif

/* Execute the production xHCI initialization and root-port scan against a
 * deterministic MMIO model. No copy of the driver's initialization logic. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define XHCI_HOST_TEST 1
#include "../arch/xhci.c"
#include "../include/usb_root.h"

#define TEST_BASE 0xE0000000u
#define TEST_OP (TEST_BASE + 0x40u)
#define TEST_DB (TEST_BASE + 0x2000u)
#define TEST_PORTS 2u
#define TEST_CNR (1u << 11)
#define TEST_LEGACY (TEST_BASE + 0x100u)
#define TEST_BIOS_OWNED (1u << 16)
#define TEST_OS_OWNED (1u << 24)
#define TEST_SMI_PRESERVE ((7u << 1) | (255u << 5) | (7u << 17))
#define TEST_SMI_EVENTS (7u << 29)

static uint32_t registers[0x10000u / 4u];
static struct pci_device controller;
static uint32_t clock_ms, initial_ready_at, reset_started_at, reset_ready_at;
static uint32_t power_at[TEST_PORTS], reset_at[TEST_PORTS];
static uint32_t powered_ports, enable_commands, operational_writes;
static uint32_t warm_resets;
static uint32_t event_producer, producer_cycle;
static uint32_t led_control_requests;
static uint32_t ep0_resets, ep0_stops, ep0_dequeues;
static uint32_t disable_commands, control_nak_slot, required_control_requests;
static uint32_t report_protocol_requests, boot_protocol_requests;
static uint8_t last_led_report;
static bool led_stall_once, led_nak_once, stop_leaves_running;
static bool hid_model, descriptor_nak_once, report_protocol_stall_once;
static uint32_t key_makes;
static bool permanent_cnr, resetting, power_switching, connected[TEST_PORTS];
static bool legacy_enabled, legacy_stubborn, legacy_force_rejected;
static bool cnr_requires_handoff, disconnected_mmio, command_timeout;
static uint32_t legacy_requests, legacy_force_writes, legacy_control_writes;
static uint32_t legacy_requested_at, legacy_control_initial;
static uint32_t expected_scratchpads, scratchpad_checks;
uint32_t *kernel_pd;

static uint32_t *reg_at(uintptr_t address) {
    assert(address >= TEST_BASE && address < TEST_BASE + sizeof(registers));
    assert(!(address & 3u));
    return &registers[(address - TEST_BASE) / 4u];
}

static bool not_ready(void) {
    return permanent_cnr || clock_ms < initial_ready_at ||
           (resetting && clock_ms < reset_ready_at) ||
           (cnr_requires_handoff && (*reg_at(TEST_LEGACY) & TEST_BIOS_OWNED));
}

/* Consume the DMA pointer chain as the controller does when Run is set.
 * Check the published data before the model permits the HC to start. */
static void check_scratchpad_dma(void) {
    uint64_t dcbaap = *reg_at(TEST_OP + 0x30u) |
                      ((uint64_t)*reg_at(TEST_OP + 0x34u) << 32);
    assert(dcbaap == (uintptr_t)dcbaa && dcbaap <= UINT32_MAX);
    const uint64_t *contexts = (const void *)(uintptr_t)dcbaap;
    if (!expected_scratchpads) {
        assert(contexts[0] == 0);
    } else {
        assert(contexts[0] == (uintptr_t)scratch_addresses);
        assert(contexts[0] <= UINT32_MAX && !(contexts[0] & 63u));
        const uint64_t *pages = (const void *)(uintptr_t)contexts[0];
        for (uint32_t i = 0; i < expected_scratchpads; i++) {
            assert(pages[i] <= UINT32_MAX && !(pages[i] & 4095u));
            assert(pages[i] >= (uintptr_t)scratch_pages);
            assert(pages[i] + 4096u <= (uintptr_t)scratch_pages + sizeof(scratch_pages));
            for (uint32_t j = 0; j < i; j++) assert(pages[i] != pages[j]);
            const uint8_t *page = (const void *)(uintptr_t)pages[i];
            for (uint32_t byte = 0; byte < 4096u; byte++) assert(page[byte] == 0);
        }
    }
    scratchpad_checks++;
}

uint32_t xhci_test_rd(uintptr_t address) {
    if (disconnected_mmio) return UINT32_MAX;
    if (legacy_enabled && address == TEST_LEGACY) {
        uint32_t *legacy = reg_at(address);
        if (!legacy_stubborn && legacy_requests && clock_ms >= legacy_requested_at + 10u)
            *legacy &= ~TEST_BIOS_OWNED;
        return *legacy;
    }
    if (legacy_enabled && address == TEST_LEGACY + 4u) return *reg_at(address);
    /* The synthetic Supported Protocol capability also occupies 0x100.
     * Extended capability reads remain valid while CNR is asserted. */
    if ((*reg_at(TEST_BASE + 0x10u) >> 16) == 0x40u &&
        address >= TEST_LEGACY && address < TEST_LEGACY + 16u)
        return *reg_at(address);
    /* Intel hosts need a full millisecond with no HC register accesses after
     * asserting HCRST, even before polling HCRST/CNR. */
    if (resetting) assert(clock_ms >= reset_started_at + 1u);
    if (address == TEST_OP + 4u) {
        uint32_t status = *reg_at(address);
        return not_ready() ? status | TEST_CNR : status & ~TEST_CNR;
    }
    if (address == TEST_OP && resetting) {
        if (clock_ms >= reset_started_at + 4u) *reg_at(address) &= ~2u;
        return *reg_at(address);
    }
    if (address >= TEST_OP && address < TEST_OP + 0x2000u - 0x40u) {
        /* Operational capabilities may be invalid until CNR becomes zero. */
        assert(!not_ready());
    }
    for (uint32_t port = 0; port < TEST_PORTS; port++) {
        if (address != TEST_OP + 0x400u + port * 16u) continue;
        uint32_t *status = reg_at(address);
        if ((*status & PORT_PP) && connected[port] &&
            (!power_switching || clock_ms >= power_at[port] + 20u))
            *status |= PORT_CCS | (1u << 10); /* Full-speed device. */
        if ((*status & PORT_PR) && clock_ms >= reset_at[port] + 3u)
            *status = (*status & ~PORT_PR) | PORT_PED;
        if ((*status & PORT_WPR) && clock_ms >= reset_at[port] + 3u)
            *status = (*status & ~(PORT_WPR | (15u << 5) | (15u << 10))) |
                      PORT_PED | PORT_CCS | (4u << 10);
    }
    return *reg_at(address);
}

static void complete_command(uint32_t target, uint32_t slot, uint32_t completion) {
    volatile struct trb *event = &events[event_producer];
    event->lo = target;
    event->hi = 0;
    event->status = completion << 24;
    event->control = TRB_TYPE(33) | (slot << 24) | producer_cycle;
    if (++event_producer == RING_SIZE) {
        event_producer = 0;
        producer_cycle ^= 1u;
    }
}

static void complete_control(uint32_t completion) {
    uint32_t slot = transfer_slot;
    if (completion == 6u) output_ctx(slot, 1)[0] = 2u;
    volatile struct trb *event = &events[event_producer];
    event->lo = transfer_target; event->hi = 0;
    event->status = completion << 24;
    event->control = TRB_TYPE(32) | (slot << 24) | (1u << 16) | producer_cycle;
    if (++event_producer == RING_SIZE) { event_producer = 0; producer_cycle ^= 1u; }
}

/* Report-ID keyboard deliberately differs from boot format: fallback must
 * discard this parsed state before accepting an eight-byte boot report. */
static const uint8_t hid_report_descriptor[] = {
    0x05, 1, 0x09, 6, 0xA1, 1, 0x85, 7,
    0x05, 7, 0x19, 0, 0x29, 0xE7,
    0x15, 0, 0x25, 1, 0x75, 1, 0x95, 0xE8, 0x81, 2, 0xC0,
};

static void complete_hid_request(void) {
    struct ring *ring = &devices[transfer_slot].control;
    uint32_t index = (transfer_target - (uint32_t)(uintptr_t)ring->trbs) / sizeof(struct trb);
    index = index ? index - 1u : RING_SIZE - 2u;
    if (((ring->trbs[index].control >> 10) & 63u) == 3u)
        index = index ? index - 1u : RING_SIZE - 2u;
    const struct trb *setup = &ring->trbs[index];
    uint32_t request = setup->lo & 0xFFFFu, value = setup->lo >> 16;
    if (request == 0x0681u) {
        assert(value == 0x2200u);
        assert((setup->hi >> 16) == sizeof(hid_report_descriptor));
        if (descriptor_nak_once) { descriptor_nak_once = false; return; }
        memcpy(hid_descriptor, hid_report_descriptor, sizeof(hid_report_descriptor));
    } else if (request == 0x0B21u) {
        assert(value <= 1u);
        if (value == 1u) {
            report_protocol_requests++;
            if (report_protocol_stall_once) {
                report_protocol_stall_once = false;
                complete_control(6u);
                return;
            }
        } else boot_protocol_requests++;
    } else assert(request == 0x0A21u); /* SET_IDLE */
    complete_control(1u);
}

static void complete_led_transfer(void) {
    uint32_t start = (uint32_t)(uintptr_t)devices[1].control.trbs;
    uint32_t status_index = (transfer_target - start) / sizeof(struct trb);
    uint32_t data_index = status_index ? status_index - 1u : RING_SIZE - 2u;
    uint32_t setup_index = data_index ? data_index - 1u : RING_SIZE - 2u;
    const struct trb *status = &devices[1].control.trbs[status_index];
    const struct trb *data = &devices[1].control.trbs[data_index];
    const struct trb *setup = &devices[1].control.trbs[setup_index];
    assert(setup->lo == 0x02000921u); /* SET_REPORT(Output, ID 0). */
    assert(setup->hi == 1u << 16); /* interface 0, one output byte. */
    assert(((data->control >> 10) & 63u) == 3u && !(data->control & (1u << 16)));
    assert(((status->control >> 10) & 63u) == 4u && (status->control & (1u << 16)));
    assert(data->lo == (uint32_t)(uintptr_t)led_report && data->hi == 0 && data->status == 1);
    last_led_report = *(uint8_t *)(uintptr_t)data->lo;
    if (led_nak_once) {
        led_nak_once = false;
        return; /* Device keeps NAKing: no Transfer Event before timeout. */
    }
    if (led_stall_once) output_ctx(1, 1)[0] = 2u; /* Halted. */
    volatile struct trb *event = &events[event_producer];
    /* Error completion may point at DATA rather than STATUS. */
    event->lo = led_stall_once ? (uint32_t)(uintptr_t)data : transfer_target;
    event->hi = 0;
    event->status = (led_stall_once ? 6u : 1u) << 24;
    event->control = TRB_TYPE(32) | (1u << 24) | (1u << 16) | producer_cycle;
    if (++event_producer == RING_SIZE) { event_producer = 0; producer_cycle ^= 1u; }
    led_stall_once = false;
}

void xhci_test_wr(uintptr_t address, uint32_t value) {
    assert(!disconnected_mmio); /* Never write into an absent MMIO aperture. */
    if (legacy_enabled && address == TEST_LEGACY) {
        assert(value & TEST_OS_OWNED);
        assert((value & 0xFFFFu) == 1u); /* Preserve capability ID and next. */
        if (!legacy_requests++) legacy_requested_at = clock_ms;
        if ((*reg_at(address) & TEST_BIOS_OWNED) && !(value & TEST_BIOS_OWNED)) {
            legacy_force_writes++;
            if (legacy_force_rejected) value |= TEST_BIOS_OWNED;
        }
        *reg_at(address) = value;
        return;
    }
    if (legacy_enabled && address == TEST_LEGACY + 4u) {
        assert(!(*reg_at(TEST_LEGACY) & TEST_BIOS_OWNED));
        assert(value == ((legacy_control_initial & TEST_SMI_PRESERVE) | TEST_SMI_EVENTS));
        legacy_control_writes++;
        *reg_at(address) = value;
        return;
    }
    if (resetting) assert(clock_ms >= reset_started_at + 1u);
    if (address >= TEST_OP && address < TEST_BASE + 0x10000u) {
        assert(!not_ready());
        operational_writes++;
    }
    if (address == TEST_OP) {
        *reg_at(address) = value;
        if (value & 2u) {
            assert(*reg_at(TEST_OP + 4u) & 1u); /* Halt before HCRST. */
            resetting = true;
            reset_started_at = clock_ms;
            reset_ready_at = clock_ms + 9u;
        }
        if (value & 1u) {
            check_scratchpad_dma();
            *reg_at(TEST_OP + 4u) &= ~1u;
        }
        else *reg_at(TEST_OP + 4u) |= 1u;
        return;
    }
    for (uint32_t port = 0; port < TEST_PORTS; port++) {
        if (address != TEST_OP + 0x400u + port * 16u) continue;
        uint32_t *status = reg_at(address);
        /* PED is RW1C; PLS requires LWS. Neither belongs in neutral writes. */
        assert(!(value & (PORT_PED | (15u << 5) | (1u << 16))));
        if (power_switching && (value & PORT_PP) && !(*status & PORT_PP)) {
            power_at[port] = clock_ms;
            powered_ports++;
        }
        if (value & PORT_PR) {
            assert(*status & PORT_CCS);
            assert(powered_ports == (power_switching ? TEST_PORTS : 0u));
            assert(!power_switching || clock_ms >= power_at[port] + 120u);
            reset_at[port] = clock_ms;
            *status |= PORT_PR;
        }
        if (value & PORT_WPR) {
            assert(!(value & PORT_PR));
            assert(((*status >> 5) & 15u) == 6u || ((*status >> 5) & 15u) == 10u);
            assert(powered_ports == (power_switching ? TEST_PORTS : 0u));
            assert(!power_switching || clock_ms >= power_at[port] + 20u);
            warm_resets++;
            reset_at[port] = clock_ms;
            *status |= PORT_WPR;
        }
        *status = (*status & ~PORT_PP) | (value & PORT_PP);
        *status &= ~(value & PORT_CHANGES);
        return;
    }
    if (address == TEST_DB) {
        if (command_timeout) return; /* HC never completes the submitted command. */
        const struct trb *submitted = (const void *)(uintptr_t)command_target;
        uint32_t type = (submitted->control >> 10) & 63u;
        if (type == 9u) {
            /* End enumeration after proving discovery and port reset. */
            enable_commands++;
            complete_command(command_target, 1, 9u); /* No Slots Available. */
        } else {
            uint32_t slot = submitted->control >> 24;
            assert(slot == 1u || slot == 2u);
            if (type == 10u) {
                disable_commands++;
                complete_command(command_target, slot, 1u);
                return;
            }
            assert(type == 14u || type == 15u || type == 16u); /* EP0 recovery. */
            assert(((submitted->control >> 16) & 31u) == 1u);
            if (type == 14u) {
                ep0_resets++;
                assert((output_ctx(slot, 1)[0] & 7u) == 2u);
                output_ctx(slot, 1)[0] = 3u; /* Stopped after Reset Endpoint. */
            } else if (type == 15u) {
                ep0_stops++;
                if (!stop_leaves_running && (output_ctx(slot, 1)[0] & 7u) != 2u)
                    output_ctx(slot, 1)[0] = 3u;
            } else {
                ep0_dequeues++;
                assert((output_ctx(slot, 1)[0] & 7u) == 3u);
            }
            complete_command(command_target, slot, 1u);
        }
    } else if (control_nak_slot && address == TEST_DB + control_nak_slot * 4u && value == 1u) {
        required_control_requests++; /* Unrelated device keeps NAKing EP0. */
    } else if (hid_model && address == TEST_DB + 4u && value == 1u) {
        complete_hid_request();
    } else if (address == TEST_DB + 4u && value == 1u) {
        /* Control transfer completion for the synthetic keyboard's EP0. */
        led_control_requests++;
        complete_led_transfer();
    }
    *reg_at(address) = value;
}

bool xhci_test_delay(uint32_t milliseconds) {
    clock_ms += milliseconds;
    return true;
}

void pci_init(void) {}
struct pci_device *pci_find_class_progif(uint8_t cls, uint8_t sub, uint8_t protocol) {
    assert(cls == 0x0C && sub == 3 && protocol == 0x30);
    return &controller;
}
void pci_enable_device(struct pci_device *device) { assert(device == &controller); }
void page_map(uint32_t *pd, uint32_t virtual_address, uint32_t physical_address, uint32_t flags) {
    (void)pd;
    assert(virtual_address == physical_address);
    assert((flags & (PAGE_WRITE | PAGE_PCD | PAGE_PWT)) == (PAGE_WRITE | PAGE_PCD | PAGE_PWT));
}
void paging_switch_directory(uint32_t *pd) { (void)pd; }
static uint8_t test_keyboard_leds;
uint8_t keyboard_get_leds(void) { return test_keyboard_leds; }
void keyboard_feed_scancode(uint8_t scancode) { if (scancode == 0x1Eu) key_makes++; }
void mouse_feed_event_ex(int dx, int dy, int wheel, uint8_t buttons) {
    (void)dx; (void)dy; (void)wheel; (void)buttons;
}

static void initialize_model(bool ppc, bool never_ready) {
    memset(registers, 0, sizeof(registers));
    memset(&controller, 0, sizeof(controller));
    memset(power_at, 0, sizeof(power_at));
    memset(reset_at, 0, sizeof(reset_at));
    memset(connected, 0, sizeof(connected));
    memset(port_major, 0, sizeof(port_major));
    memset(port_slot_type, 0, sizeof(port_slot_type));
    memset(port_speeds, 0, sizeof(port_speeds));
    clock_ms = powered_ports = enable_commands = operational_writes = warm_resets = 0;
    led_control_requests = ep0_resets = ep0_stops = ep0_dequeues = key_makes = 0;
    disable_commands = control_nak_slot = required_control_requests = 0;
    report_protocol_requests = boot_protocol_requests = 0;
    legacy_requests = legacy_force_writes = legacy_control_writes = 0;
    legacy_requested_at = legacy_control_initial = 0;
    expected_scratchpads = scratchpad_checks = 0;
    legacy_enabled = legacy_stubborn = legacy_force_rejected = false;
    cnr_requires_handoff = disconnected_mmio = command_timeout = false;
    hid_model = descriptor_nak_once = report_protocol_stall_once = false;
    last_led_report = 0; led_stall_once = led_nak_once = stop_leaves_running = false;
    event_producer = 0; producer_cycle = 1;
    initial_ready_at = 8;
    resetting = false; permanent_cnr = never_ready; power_switching = ppc;
    controller.bar[0] = TEST_BASE;
    controller.vendor_id = 0x8086u;
    controller.device_id = 0xA36Du;
    *reg_at(TEST_BASE) = 0x01000040u; /* xHCI 1.0; CAPLENGTH 0x40. */
    *reg_at(TEST_BASE + 4u) = (TEST_PORTS << 24) | MAX_SLOTS;
    *reg_at(TEST_BASE + 0x10u) = (ppc ? 8u : 0u) | 4u; /* 64-byte contexts. */
    *reg_at(TEST_BASE + 0x14u) = TEST_DB - TEST_BASE;
    *reg_at(TEST_BASE + 0x18u) = 0x3000u;
    *reg_at(TEST_OP + 4u) = 1u; /* Halted, initially not ready. */
    *reg_at(TEST_OP + 8u) = 1u; /* 4 KiB DMA pages. */
    if (!ppc)
        for (uint32_t port = 0; port < TEST_PORTS; port++)
            *reg_at(TEST_OP + 0x400u + port * 16u) = PORT_PP;
    /* The production driver publishes 32-bit DMA addresses. Compile this
     * harness as non-PIE so its actual static DMA objects have low addresses. */
    assert((uintptr_t)&cmd_ring <= UINT32_MAX);
    assert((uintptr_t)&devices <= UINT32_MAX);
    assert((uintptr_t)&events <= UINT32_MAX);
    for (uint32_t slot = 0; slot <= MAX_SLOTS; slot++)
        assert(((uintptr_t)device_contexts[slot] & 4095u) + sizeof(device_contexts[slot]) <= 4096u);
    assert(((uintptr_t)input_context & 4095u) + sizeof(input_context) <= 4096u);
    assert(((uintptr_t)dcbaa & 4095u) + sizeof(dcbaa) <= 4096u);
    assert(((uintptr_t)scratch_addresses & 4095u) + sizeof(scratch_addresses) <= 4096u);
    assert(((uintptr_t)&erst & 4095u) + sizeof(erst) <= 4096u);
    assert(((uintptr_t)events & 65535u) + sizeof(events) <= 65536u);
    assert(((uintptr_t)cmd_ring.trbs & 65535u) + sizeof(cmd_ring.trbs) <= 65536u);
    for (uint32_t i = 0; i < MAX_ENDPOINTS; i++)
        assert(((uintptr_t)endpoints[i].ring.trbs & 65535u) + sizeof(endpoints[i].ring.trbs) <= 65536u);
    for (uint32_t slot = 0; slot <= MAX_SLOTS; slot++)
        assert(((uintptr_t)devices[slot].control.trbs & 65535u) + sizeof(devices[slot].control.trbs) <= 65536u);
}

static void test_scratchpad_pages(uint32_t count) {
    initialize_model(false, false);
    expected_scratchpads = count;
    /* HCSPARAMS2 Max Scratchpad Buffers is split across bits 31:27/25:21.
     * Keep adjacent Scratchpad Restore/IST fields set to catch bad masks. */
    *reg_at(TEST_BASE + 8u) = ((count & 31u) << 27) |
                             ((count >> 5) << 21) | (1u << 26) | 15u;
    controller.device_id = 0xA2AFu; /* Reported Intel controller. */
    /* A previous HC may have written these buffers before a reset. */
    memset(scratch_pages, 0xA5, sizeof(scratch_pages));
    xhci_init();
    struct usb_input_status status;
    xhci_input_status(&status);
    assert(running && !busy && status.running && !status.error);
    assert(status.pci_id == 0xA2AF8086u);
    assert(scratchpad_checks == 1u);
    printf("PASS: %u scratchpad pages initialized and published before controller start\n", count);
}

static void test_excess_scratchpad_pages(uint32_t count) {
    initialize_model(false, false);
    expected_scratchpads = count;
    *reg_at(TEST_BASE + 8u) = ((count & 31u) << 27) | ((count >> 5) << 21);
    xhci_init();
    struct usb_input_status status;
    xhci_input_status(&status);
    assert(!running && !busy && !status.running);
    assert(status.error && strstr(status.error, "too many scratchpad pages"));
    assert(status.error_detail == count);
    assert(!scratchpad_checks && !operational_writes && !clock_ms);
    printf("PASS: %u scratchpad pages rejected with exact count before controller writes\n", count);
}

static void test_unpowered_root_ports(void) {
    initialize_model(true, false);
    connected[0] = true;
    /* The connected device is invisible before power settles. */
    assert(!(*reg_at(TEST_OP + 0x400u) & (PORT_PP | PORT_CCS)));
    xhci_init();
    assert(running && !busy);
    assert(context_size == 64);
    assert(powered_ports == TEST_PORTS);
    assert(enable_commands == 1);
    assert(reset_at[0] >= power_at[0] + 120u);
    assert(reset_at[1] == 0); /* Empty ports receive power but no reset. */
    puts("PASS: initially unpowered root ports, power settling, debounce, enumeration");
}

static void test_always_powered_root_ports(void) {
    initialize_model(false, false);
    connected[0] = true;
    xhci_init();
    assert(running && !busy);
    assert(powered_ports == 0);
    assert(enable_commands == 1);
    assert(clock_ms >= initial_ready_at + 9u);
    puts("PASS: initial and post-reset CNR, always-powered root port");
}

static void test_permanent_cnr(void) {
    initialize_model(true, true);
    xhci_init();
    assert(!running && !busy);
    assert(operational_writes == 0);
    assert(powered_ports == 0 && enable_commands == 0);
    assert(clock_ms >= 100u && clock_ms <= 5000u);
    struct usb_input_status status;
    xhci_input_status(&status);
    assert(!status.running && status.error && strstr(status.error, "not ready"));
    assert(status.error_detail & TEST_CNR);
    assert(!status.keyboards && !status.mice);
    puts("PASS: permanent CNR times out without touching operational registers");
}

static void prepare_legacy_handoff(bool stubborn, bool reject_force, bool handoff_cnr) {
    legacy_enabled = true;
    legacy_stubborn = stubborn;
    legacy_force_rejected = reject_force;
    cnr_requires_handoff = handoff_cnr;
    *reg_at(TEST_BASE + 0x10u) |= ((TEST_LEGACY - TEST_BASE) / 4u) << 16;
    *reg_at(TEST_LEGACY) = TEST_BIOS_OWNED | 1u;
    /* Mix enabled SMI sources, preserve fields and reserved bits. The write
     * model requires preservation and clears all forbidden bits exactly. */
    legacy_control_initial = (5u << 1) | (0xABu << 5) | (5u << 17) |
                             1u | (1u << 4) | (7u << 13) | (0xAAu << 21) | (3u << 29);
    *reg_at(TEST_LEGACY + 4u) = legacy_control_initial;
}

static void test_legacy_handoff(bool stubborn, bool reject_force, bool handoff_cnr) {
    initialize_model(false, false);
    prepare_legacy_handoff(stubborn, reject_force, handoff_cnr);
    xhci_init();
    assert(!busy && legacy_requests >= 1u);
    assert(legacy_force_writes == (stubborn ? 1u : 0u));
    struct usb_input_status status;
    xhci_input_status(&status);
    if (reject_force) {
        assert(!running && !status.running);
        assert(status.error && strstr(status.error, "BIOS"));
        assert(status.error_detail & TEST_BIOS_OWNED);
        assert(operational_writes == 0 && legacy_control_writes == 0);
        assert(clock_ms >= 2500u && clock_ms <= 3000u);
        puts("PASS: rejected BIOS ownership takeover fails safely with a persistent reason");
        return;
    }
    assert(running && status.running && !status.error);
    assert(!(*reg_at(TEST_LEGACY) & TEST_BIOS_OWNED));
    assert(*reg_at(TEST_LEGACY) & TEST_OS_OWNED);
    assert(legacy_control_writes == 1u);
    if (stubborn) assert(clock_ms >= 2500u && clock_ms <= 3000u);
    else assert(clock_ms >= 10u && clock_ms < 100u);
    printf("PASS: %s BIOS handoff%s preserves legacy fields and disables SMI sources\n",
           stubborn ? "forced" : "cooperative", handoff_cnr ? " before CNR release" : "");
}

static void test_high_mmio_diagnostics(void) {
    initialize_model(false, false);
    controller.bar[0] = TEST_BASE | 4u; /* 64-bit BAR. */
    controller.bar[1] = 1u;
    xhci_init();
    struct usb_input_status status;
    xhci_input_status(&status);
    assert(!running && !busy && !status.running);
    assert(status.error && strstr(status.error, "4 GiB"));
    assert(status.pci_id == ((uint32_t)controller.device_id << 16 | controller.vendor_id));
    assert(status.mmio_low == TEST_BASE && status.mmio_high == 1u);
    assert(operational_writes == 0 && clock_ms == 0);
    puts("PASS: high PCI MMIO reports its full address and controller identity");
}

static void test_disconnected_mmio(void) {
    initialize_model(false, false);
    disconnected_mmio = true;
    xhci_init();
    struct usb_input_status status;
    xhci_input_status(&status);
    assert(!running && !busy && !status.running);
    assert(status.error && strstr(status.error, "MMIO"));
    assert(operational_writes == 0 && clock_ms == 0);
    puts("PASS: all-ones MMIO is rejected before controller writes");
}

static void test_command_timeout_diagnostics(void) {
    initialize_model(false, false);
    connected[0] = true;
    command_timeout = true;
    xhci_init();
    struct usb_input_status status;
    xhci_input_status(&status);
    assert(!running && !busy && !status.running);
    assert(status.error && strstr(status.error, "command"));
    assert(status.error_detail == 9u); /* The first Enable Slot command. */
    assert(!status.keyboards && !status.mice);
    assert(*reg_at(TEST_OP + 4u) & 1u);
    puts("PASS: enumeration command timeout survives controller-stop cleanup in diagnostics");
}

static void test_usb3_error_link(uint32_t link_state) {
    initialize_model(true, false);
    /* Supported Protocol capability marks port 1 as SuperSpeed. It remains
     * in Inactive/Compliance with CCS=0 until the driver issues WPR. */
    *reg_at(TEST_BASE + 0x10u) |= 0x40u << 16;
    *reg_at(TEST_BASE + 0x100u) = (3u << 24) | 2u;
    *reg_at(TEST_BASE + 0x108u) = 1u | (1u << 8);
    *reg_at(TEST_OP + 0x400u) = link_state << 5;
    xhci_init();
    assert(running && !busy);
    assert(warm_resets == 1 && enable_commands == 1);
    assert(port_major[0] == 3);
    assert((*reg_at(TEST_OP + 0x400u) & (PORT_PED | PORT_CCS)) == (PORT_PED | PORT_CCS));
    printf("PASS: USB3 link state %u without CCS recovers via warm reset\n", link_state);
}

static void test_interrupt_intervals(void) {
    for (uint32_t speed = 1; speed <= 2; speed++) {
        assert(interval_code(speed, 1) == 3);
        assert(interval_code(speed, 2) == 4);
        assert(interval_code(speed, 3) == 4);
        assert(interval_code(speed, 10) == 6);
        assert(interval_code(speed, 127) == 9);
        assert(interval_code(speed, 128) == 10);
        assert(interval_code(speed, 255) == 10);
    }
    for (uint32_t speed = 3; speed <= 4; speed++) {
        assert(interval_code(speed, 1) == 0);
        assert(interval_code(speed, 4) == 3);
        assert(interval_code(speed, 16) == 15);
    }
    puts("PASS: interrupt scheduling intervals match USB speed and descriptor bInterval");
}

static void prepare_keyboard_led_endpoint(void) {
    struct endpoint *ep = &endpoints[0];
    memset(ep, 0, sizeof(*ep));
    ep->active = 1; ep->slot = 1; ep->dci = 3; ep->interface = 0;
    usb_hid_init(&ep->hid, 1);
    ep->bytes = 8;
    devices[1].used = 1;
    ring_init(&devices[1].control);
    ring_init(&ep->ring);
    output_ctx(1, 1)[0] = 1u; /* Running. */
}

static void test_keyboard_led_sync(void) {
    initialize_model(false, false);
    xhci_init();
    assert(running && !busy);
    prepare_keyboard_led_endpoint();
    test_keyboard_leds = 1u; /* NumLock. */
    service_keyboard_leds();
    assert(led_control_requests == 1 && last_led_report == 1);
    assert(endpoints[0].leds_synced && endpoints[0].leds == 1);
    service_keyboard_leds();
    assert(led_control_requests == 1); /* no duplicate SET_REPORT */
    test_keyboard_leds = 3u; /* NumLock + CapsLock. */
    service_keyboard_leds();
    assert(led_control_requests == 2 && last_led_report == 3);
    puts("PASS: keyboard LED initialization, changes, and deduplicated reports");
}

static void test_keyboard_led_stall(void) {
    initialize_model(false, false);
    xhci_init();
    assert(running && !busy);
    prepare_keyboard_led_endpoint();
    test_keyboard_leds = 1u;
    led_stall_once = true;
    service_keyboard_leds();
    assert(led_control_requests == 1 && endpoints[0].leds_disabled);
    assert(ep0_stops == 1 && ep0_resets == 1 && ep0_dequeues == 1);
    assert(endpoints[0].active); /* STALL must not disable keyboard input. */
    service_keyboard_leds();
    assert(led_control_requests == 1); /* no retry flood */
    puts("PASS: LED SET_REPORT STALL disables LED sync but preserves input");
}

static void verify_keyboard_input(void) {
    struct endpoint *ep = &endpoints[0];
    service_endpoints();
    assert(ep->active && ep->pending);
    memset(ep->report, 0, sizeof(ep->report));
    ep->report[2] = 4; /* HID Usage A. */
    volatile struct trb *event = &events[event_producer];
    event->lo = ep->target; event->hi = 0;
    event->status = 1u << 24;
    event->control = TRB_TYPE(32) | (1u << 24) | (3u << 16) | producer_cycle;
    if (++event_producer == RING_SIZE) { event_producer = 0; producer_cycle ^= 1u; }
    process_events();
    assert(!ep->pending && key_makes == 1);
    usb_hid_release(&ep->hid);
}

static void test_keyboard_led_timeout(bool unsafe_stop) {
    initialize_model(false, false);
    xhci_init();
    assert(running && !busy);
    prepare_keyboard_led_endpoint();
    test_keyboard_leds = 1u;
    led_nak_once = true;
    stop_leaves_running = unsafe_stop;
    uint32_t started = clock_ms;
    service_keyboard_leds();
    assert(clock_ms - started >= 500u && clock_ms - started <= 2000u);
    assert(led_control_requests == 1 && endpoints[0].leds_disabled);
    assert(ep0_stops == 1 && ep0_resets == 0);
    if (unsafe_stop) {
        assert(!running && !endpoints[0].active);
        assert(ep0_dequeues == 0); /* Never reuse DMA while EP0 still runs. */
        assert(*reg_at(TEST_OP + 4u) & 1u);
        puts("PASS: unsafe EP0 state after Stop Endpoint safely halts controller");
    } else {
        assert(running && endpoints[0].active && ep0_dequeues == 1);
        verify_keyboard_input();
        service_keyboard_leds();
        assert(led_control_requests == 1); /* Optional output is not retried. */
        puts("PASS: LED timeout recovers EP0 while keyboard reports continue");
    }
}

static void test_unrelated_control_timeout(bool unsafe_stop, bool keyboard_first) {
    initialize_model(false, false);
    xhci_init();
    assert(running && !busy);
    if (keyboard_first) prepare_keyboard_led_endpoint();
    devices[2].used = 1;
    ring_init(&devices[2].control);
    output_ctx(2, 1)[0] = 1u;
    control_nak_slot = 2u;
    stop_leaves_running = unsafe_stop;
    uint32_t started = clock_ms;
    assert(control(2, 0x80, 6, 0x100, 0, 8, descriptors) == -1);
    assert(clock_ms - started >= 500u && clock_ms - started <= 2000u);
    assert(required_control_requests == 1u && ep0_stops == 1u);
    if (unsafe_stop) {
        assert(!running && ep0_dequeues == 0u);
        assert(*reg_at(TEST_OP + 4u) & 1u);
        puts("PASS: required EP0 timeout with unsafe DMA ownership halts controller");
    } else {
        assert(running && ep0_dequeues == 1u);
        remove_device(2);
        assert(!devices[2].used && disable_commands == 1u);
        if (!keyboard_first) prepare_keyboard_led_endpoint();
        verify_keyboard_input();
        struct usb_input_status status;
        xhci_input_status(&status);
        assert(status.running && status.keyboards == 1u && !status.mice);
        printf("PASS: unrelated required EP0 timeout preserves %s keyboard input\n",
               keyboard_first ? "existing" : "subsequent");
    }
}

static void test_hid_fallback(bool descriptor_timeout, bool report_stall, bool boot) {
    initialize_model(false, false);
    xhci_init();
    assert(running && !busy);
    prepare_keyboard_led_endpoint();
    struct endpoint *ep = &endpoints[0];
    ep->protocol = boot ? 1u : 0u;
    ep->report_descriptor = sizeof(hid_report_descriptor);
    hid_model = true;
    descriptor_nak_once = descriptor_timeout;
    report_protocol_stall_once = report_stall;
    bool configured = setup_hid_endpoint(ep);
    assert(running);
    if (descriptor_timeout && !boot) {
        assert(!configured && !boot_protocol_requests && !report_protocol_requests);
        puts("PASS: report-only HID descriptor timeout leaves controller available");
        return;
    }
    assert(configured);
    if (descriptor_timeout || report_stall) {
        assert(boot_protocol_requests == 1u && !ep->hid.parsed);
        assert(ep->hid.report_bytes == 8u);
        assert(ep0_stops == 1u && ep0_dequeues == 1u);
        if (report_stall) assert(ep0_resets == 1u && report_protocol_requests == 1u);
        verify_keyboard_input();
        printf("PASS: HID %s falls back to working boot keyboard reports\n",
               descriptor_timeout ? "descriptor timeout" : "report protocol STALL");
    } else {
        assert(!boot_protocol_requests && report_protocol_requests == 1u);
        assert(ep->hid.parsed && ep->hid.has_ids && ep->hid.has_keyboard);
        puts("PASS: valid HID descriptor retains report protocol and report IDs");
    }
}

/* The native BOT driver passes the last addressable sector to usb_root_find.
 * Assert that even rejected layouts never attempt a read past that sector. */
static uint8_t root_disk[128 * 512];
static bool root_read(uint32_t lba, void *out, uint32_t count) {
    assert(lba < 128 && count && count <= 128 - lba);
    memcpy(out, root_disk + lba * 512, count * 512);
    return true;
}

static void root_le32(uint8_t *p, uint32_t value) {
    for (unsigned i = 0; i < 4; i++) p[i] = value >> (8 * i);
}

static void root_gpt_checksums(void) {
    uint8_t *header = root_disk + 512;
    root_le32(header + 88, ~usb_root_crc(UINT32_MAX, root_disk + 1024, 128 * 128));
    root_le32(header + 16, 0);
    root_le32(header + 16, ~usb_root_crc(UINT32_MAX, header, 92));
}

static void test_usb_root(void) {
    struct usb_root_range range;
    uint8_t *mbr = root_disk + 446, *header = root_disk + 512, *sb = root_disk + 1024;
    root_le32(sb + 4, 16);
    root_le32(sb + 56, 0x0001ef53);
    memcpy(sb + 120, "ANTIGRAVITY", 12);
    assert(usb_root_find(root_read, 127, &range) && !range.first && range.count == 128);
    assert(!usb_root_find(root_read, UINT32_MAX, &range));
    memcpy(root_disk + 42 * 512, sb, 512);
    memset(sb, 0, 512);
    sb = root_disk + 42 * 512;
    memcpy(sb + 120, "AKAOS", 6);
    root_disk[510] = 0x55;
    root_disk[511] = 0xaa;
    mbr[4] = 0x83;
    root_le32(mbr + 8, 40);
    root_le32(mbr + 12, 32);
    assert(usb_root_find(root_read, 127, &range) && range.first == 40 && range.count == 32);
    root_le32(mbr + 12, UINT32_MAX);
    assert(!usb_root_find(root_read, 127, &range));
    root_le32(mbr + 12, 32);

    /* A protective entry must take precedence over the valid hybrid MBR. */
    mbr[16 + 4] = 0xee;
    assert(!usb_root_find(root_read, 127, &range));
    memcpy(header, "EFI PART", 8);
    root_le32(header + 8, 0x10000);
    header[12] = 92;
    header[24] = 1;
    header[32] = 127;
    header[40] = 34;
    header[48] = 94;
    header[72] = 2;
    header[80] = header[84] = 128;
    uint8_t *entry = root_disk + 1024 + 127 * 128;
    memcpy(entry, "\xaf\x3d\xc6\x0f\x83\x84\x72\x47\x8e\x79\x3d\x69\xd8\x47\x7d\xe4", 16);
    entry[32] = 40;
    entry[40] = 71;
    root_gpt_checksums();
    assert(usb_root_find(root_read, 127, &range) && range.first == 40 && range.count == 32);
    header[16] ^= 1;
    assert(!usb_root_find(root_read, 127, &range));
    header[16] ^= 1;
    entry[56] ^= 1;
    assert(!usb_root_find(root_read, 127, &range));
    entry[56] ^= 1;
    /* Recompute both CRCs for each structurally invalid partition table. */
    uint8_t *fields[] = {header + 48, header + 80, header + 84, entry, entry + 40, entry + 44,
                         sb + 120, sb + 58, sb + 24, sb + 4};
    for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        *fields[i] ^= 1;
        root_gpt_checksums();
        assert(!usb_root_find(root_read, 127, &range));
        *fields[i] ^= 1;
    }
    root_gpt_checksums();
    assert(usb_root_find(root_read, 127, &range));
    puts("PASS: raw, MBR and GPT USB roots, partition bounds, CRCs, ext2 state and labels");
}

int main(void) {
    test_usb_root();
    test_scratchpad_pages(0);
    test_scratchpad_pages(1);
    test_scratchpad_pages(31);
    test_scratchpad_pages(32);
    test_scratchpad_pages(34);
    test_scratchpad_pages(64);
    test_scratchpad_pages(0); /* Reset after a nonzero count must clear DCBAA[0]. */
    test_excess_scratchpad_pages(65);
    test_excess_scratchpad_pages(1023);
    test_unpowered_root_ports();
    test_always_powered_root_ports();
    test_permanent_cnr();
    test_legacy_handoff(false, false, false);
    test_legacy_handoff(true, false, false);
    test_legacy_handoff(true, true, false);
    test_legacy_handoff(false, false, true);
    test_legacy_handoff(true, false, true);
    test_high_mmio_diagnostics();
    test_disconnected_mmio();
    test_command_timeout_diagnostics();
    test_usb3_error_link(6);
    test_usb3_error_link(10);
    test_interrupt_intervals();
    test_keyboard_led_sync();
    test_keyboard_led_stall();
    test_keyboard_led_timeout(false);
    test_keyboard_led_timeout(true);
    test_unrelated_control_timeout(false, true);
    test_unrelated_control_timeout(false, false);
    test_unrelated_control_timeout(true, true);
    test_hid_fallback(true, false, true);
    test_hid_fallback(false, true, true);
    test_hid_fallback(false, false, true);
    test_hid_fallback(true, false, false);
    return EXIT_SUCCESS;
}

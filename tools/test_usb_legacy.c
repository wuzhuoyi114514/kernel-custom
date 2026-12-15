/* Exercise the USB 1.x/2.0 bus and real HID decoder with a simulated host.
 * Hardware schedules, data toggles and root ports are exercised in QEMU. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../arch/usb.c"

static uint8_t page[USB_PAGE], reports[USB_PIPES][USB_HID_MAX_REPORT_BYTES];
static uint32_t table[1024];
static unsigned pauses, schedules, leds, controls, releases, makes, hub_polls;
static bool present, error, paused, irq;
static int keyboard_length;
static const uint8_t composite[] = {
    9, 2, 59, 0, 2, 7, 0, 0x80, 50,
    9, 4, 3, 0, 1, 3, 1, 1, 0, 9, 0x21, 0x11, 1, 0, 1, 0x22, 42, 0,
    7, 5, 0x81, 3, 8, 0, 10,
    9, 4, 6, 0, 1, 3, 1, 2, 0, 9, 0x21, 0x11, 1, 0, 1, 0x22, 57, 0,
    7, 5, 0x82, 3, 4, 0, 4,
};

uint8_t keyboard_get_leds(void) { return 1; }
void keyboard_feed_scancode(uint8_t code) {
    if (code == 0x1e) makes++;
    else if (code == 0x9e) releases++;
    else assert(0);
}
void mouse_feed_event_ex(int x, int y, int wheel, uint8_t buttons) {
    (void)x; (void)y; (void)wheel; (void)buttons;
}
void xhci_input_status(struct usb_input_status *s) { *s = (struct usb_input_status){0}; }
void xhci_tick(uint32_t ms) { (void)ms; assert(0); }
void xhci_poll(void) { assert(0); }
void xhci_init(void) { assert(0); }
void pci_init(void) {}
struct pci_device *pci_find_class_progif(uint8_t cls, uint8_t sub, uint8_t prog) {
    (void)cls; (void)sub; (void)prog; return NULL;
}
void pci_enable_device(struct pci_device *p) { (void)p; assert(0); }
uint32_t *kernel_pd;
void *pmm_alloc_page(void) { assert(0); }
void pmm_free_frame(uint32_t frame) { (void)frame; assert(0); }
void page_map(uint32_t *pd, uint32_t va, uint32_t pa, uint32_t flags) {
    (void)pd; (void)va; (void)pa; (void)flags; assert(0);
}
uint32_t page_get_phys(uint32_t *pd, uint32_t va) { (void)pd; (void)va; assert(0); }
void paging_switch_directory(uint32_t *pd) { (void)pd; assert(0); }

static int request(struct usb_device *dev) {
    assert(!irq);
    controls++;
    struct usb_setup_packet r = dev->host->setup;
    if (r.bmRequestType == 0xa3 && r.bRequest == 0) {
        assert(r.wIndex == 1 && r.wLength == 4);
        hub_polls++;
        memset(page, 0, 4);
        return 4;
    }
    if (r.bRequest == 6 && r.wValue == 0x100) {
        memset(page, 0, 18);
        page[0] = 18; page[1] = 1; page[7] = 8; page[17] = 1;
        return r.wLength;
    }
    if (r.bRequest == 6 && r.wValue == 0x200) {
        assert(r.wLength == 9 || r.wLength == sizeof(composite));
        memcpy(page, composite, r.wLength); return r.wLength;
    }
    if (r.bRequest == 5) { assert(!dev->address && r.wValue == 1); return 0; }
    if (r.bRequest == 9 && !r.bmRequestType) { assert(r.wValue == 7); return 0; }
    if (r.bRequest == 1) { assert(r.wIndex == 0x82); return -1; }
    assert(r.wIndex == 3 || r.wIndex == 6);
    if (r.bRequest == 6) { /* Report descriptor STALL forces boot protocol. */
        assert(r.wValue == 0x2200 && r.wLength == (r.wIndex == 3 ? 42 : 57));
        return -1;
    }
    if (r.bRequest == 11) { assert(r.wValue == 0); return 0; }
    if (r.bRequest == 9) {
        assert(r.wIndex == 3 && r.wValue == 0x200 && r.wLength == 1 && page[0] == 1);
        leds++; return -1; /* LED STALL must leave input running. */
    }
    assert(r.bRequest == 10); return 0;
}
static bool healthy(struct usb_host *h) { (void)h; return true; }
static uint32_t port(struct usb_host *h, unsigned i) {
    (void)h; assert(i == 0 && !irq); return present ? USB_ENABLED | USB_CONNECTED : 0;
}
static enum usb_speed reset(struct usb_host *h, unsigned i) {
    (void)h; (void)i; assert(!irq); return USB_LOW;
}
static bool pause_host(struct usb_host *h) {
    (void)h; assert(!irq && !paused); pauses++; paused = true; return true;
}
static bool schedule(struct usb_host *h) {
    assert(!irq && paused); schedules++; paused = false;
    usb_periodic_links(h, 1024, 0x1000, 16, 2, 1); return true;
}
static int complete(struct usb_host *h, unsigned i) {
    assert(!paused);
    if (h->pipes[i]->number == 1 && keyboard_length) {
        keyboard_length = 0; return 8;
    }
    if (h->pipes[i]->number == 2 && error) { error = false; return -1; }
    return USB_PENDING;
}
static void arm(struct usb_host *h, unsigned i) { assert(h->pipes[i]); }
const struct usb_host_ops ohci_ops = {0}, ehci_ops = {0};
const struct usb_host_ops uhci_ops = {
    .name = "model", .control = request, .healthy = healthy, .port = port, .reset = reset,
    .pause = pause_host, .schedule = schedule, .complete = complete, .arm = arm,
};
static struct pci_device pci = {.vendor_id = 0x8086, .device_id = 0x7020};

static void test_config(struct usb_host *h) {
    struct usb_device *dev = &devices[1];
    for (unsigned n = 0; n < sizeof(composite); n++) {
        memcpy(page, composite, sizeof(composite));
        dev->host = h; dev->speed = USB_LOW;
        page[n] = 0xff;
        (void)parse_config(dev, sizeof(composite));
        detach(1);
        for (unsigned i = 0; i < USB_PIPES; i++) assert(!h->pipes[i] && !pipes[i].dev);
    }
    const unsigned bad[] = {0, 9, 18, 27, 34, 43, 52, 58};
    for (unsigned i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) {
        memcpy(page, composite, sizeof(composite));
        dev->host = h; dev->speed = USB_LOW;
        page[bad[i]] = 0;
        assert(parse_config(dev, sizeof(composite)) < 0);
        detach(1);
    }
    memcpy(page, composite, sizeof(composite));
    dev->host = h; dev->speed = USB_LOW;
    page[54] = 0x81; /* duplicate endpoint */
    assert(parse_config(dev, sizeof(composite)) < 0);
    detach(1);
    puts("PASS: malformed descriptors, duplicate endpoints and partial allocation cleanup");
}
int main(void) {
    struct usb_host *h = hosts;
    host_count = 1;
    *h = (struct usb_host){.ops = &uhci_ops, .pci = &pci, .running = 1, .ports = 1,
                          .frames = table, .data = page, .report = reports};
    test_config(h);
    present = true;
    usb_poll();
    struct usb_input_status status;
    usb_input_status(&status);
    assert(status.running && status.uhci == 1 && status.keyboards == 1 && status.mice == 1);
    assert(leds == 1 && !paused && schedules == 1);
    for (unsigned frame = 0; frame < 1024; frame++) {
        assert(table[frame] == (frame % 8 == 0 ? 0x1002u : frame % 4 == 0 ? 0x1012u : 1u));
    }
    assert(pipes[0].link == 0x1012 && pipes[1].link == 1);
    puts("PASS: composite boot fallback, low-speed periodic links and optional LED failure");
    reports[0][2] = 4; keyboard_length = 8; error = true;
    unsigned before = controls;
    irq = true; usb_tick(10); irq = false;
    assert(makes == 1 && controls == before && schedules == 1);
    usb_poll();
    assert(!paused && !h->pipes[1] && schedules == 2 && leds == 1);
    present = false; usb_tick(100); usb_poll();
    assert(releases == 1 && !paused && pauses == schedules);
    usb_input_status(&status);
    assert(!status.keyboards && !status.mice);
    /* A second disconnect after the only pipe has already failed must
     * restart all other queues, even when detach frees no more pipes. */
    devices[1] = (struct usb_device){.host = h, .address = 1};
    before = schedules; usb_tick(100); usb_poll();
    assert(!paused && schedules == before + 1 && pauses == schedules);
    present = true; usb_tick(100); usb_poll();
    assert(leds == 2 && h->pipes[0] && h->pipes[1] && !paused);
    puts("PASS: IRQ isolation, clear-halt failure, detach before reconnect and address reuse");

    /* Model a second port behind a hub whose notification endpoint fails.
     * Polling must still release the child key when GET_STATUS says absent. */
    devices[1].ports = 1;
    pipes[1].hub = 1;
    devices[2] = (struct usb_device){.host = h, .address = 2, .parent = 1, .port = 1, .depth = 1};
    pipes[0].dev = &devices[2];
    keyboard_length = 8; error = true;
    usb_tick(10); usb_poll();
    assert(makes == 2 && releases == 1 && devices[1].poll_hub && !h->pipes[1]);
    usb_tick(100); usb_poll();
    assert(hub_polls == 1 && releases == 2 && !devices[2].host && !h->pipes[0]);
    usb_tick(500); usb_poll(); assert(hub_polls == 1);
    usb_tick(500); usb_poll(); assert(hub_polls == 2);
    puts("PASS: hub polling preserves disconnect detection after a failed status endpoint");
}

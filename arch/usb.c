/* USB input dispatch and the shared USB 1.x/2.0 bus driver. xHCI manages
 * addresses and endpoint contexts in hardware and keeps its own slot layer. */
#include "usb_legacy.h"
#include "keyboard.h"
#include "string.h"

#define MAX_HOSTS 8u
#define MAX_DEVICES 32u
#define MAX_DEPTH 5u
static struct usb_host hosts[MAX_HOSTS];
static struct usb_device devices[MAX_DEVICES + 1]; /* slot number = USB address */
static struct usb_pipe pipes[USB_PIPES];
static unsigned host_count;
static uint32_t elapsed, next_scan;
static volatile bool busy;
static bool have_xhci;
_Static_assert(USB_PIPES * USB_HID_MAX_REPORT_BYTES <= USB_PAGE, "interrupt buffers exceed DMA page");

bool usb_reg_wait(struct usb_host *h, unsigned reg, uint32_t mask, uint32_t value, unsigned ms) {
    for (;;) {
        uint32_t status = reg_read(h, reg);
        if (status == UINT32_MAX) return false;
        if ((status & mask) == value) return true;
        if (!ms-- || !pit_delay_ms(1)) return false;
    }
}

/* Power-of-two periods form a tree. A slow queue can always link to the
 * same faster queue on each of its frames. HCCA only has 32 entries. */
void usb_periodic_links(struct usb_host *h, unsigned frames, uint32_t first,
                        unsigned stride, uint32_t flags, uint32_t tail) {
    for (unsigned period = 1; period <= frames; period <<= 1) {
        for (unsigned i = 0; i < USB_PIPES; i++) {
            struct usb_pipe *p = h->pipes[i];
            if (!p || p->recover || p->period != period) continue;
            p->link = tail;
            tail = (first + i * stride) | flags;
        }
        for (unsigned i = period; i < frames; i += period * 2) h->frames[i] = tail;
    }
    h->frames[0] = tail;
}

static int control(uint32_t slot, uint8_t type, uint8_t request, uint16_t value,
                   uint16_t index, uint16_t length, void *data) {
    struct usb_device *dev = &devices[slot];
    struct usb_host *h = dev->host;
    if (!h->running || length > USB_PAGE || (length && data != h->data)) return -1;
    h->setup = (struct usb_setup_packet){type, request, value, index, length};
    return h->ops->control(dev);
}

static void release_pipe(struct usb_pipe *p) {
    struct usb_host *h = p->dev->host;
    if (p->scheduled && !p->hub) usb_hid_release(&p->hid);
    h->pipes[p - pipes] = NULL;
    h->dirty = 1;
    p->dev = NULL;
}

/* Descriptors and reports stay in their controller's private DMA pages.
 * Dropping software references cannot make them available to another host. */
static void detach(unsigned slot) {
    struct usb_device *dev = &devices[slot];
    for (unsigned i = 1; i <= MAX_DEVICES; i++)
        if (devices[i].host && devices[i].parent == slot) detach(i);
    for (unsigned i = 0; i < USB_PIPES; i++)
        if (pipes[i].dev == dev) release_pipe(&pipes[i]);
    dev->host = NULL;
}

static unsigned child(struct usb_host *h, unsigned parent, unsigned port) {
    for (unsigned i = 1; i <= MAX_DEVICES; i++)
        if (devices[i].host == h && devices[i].parent == parent && devices[i].port == port) return i;
    return 0;
}

static struct usb_pipe *new_pipe(struct usb_device *dev) {
    for (unsigned i = 0; i < USB_PIPES; i++) {
        if (pipes[i].dev) continue;
        struct usb_pipe *p = &pipes[i];
        memset(p, 0, sizeof(*p));
        p->dev = dev;
        p->leds = 0xff;
        dev->host->pipes[i] = p;
        dev->host->dirty = 1;
        return p;
    }
    return NULL;
}

/* Keep just endpoint metadata before reusing the control page for reports.
 * Only the default alternate setting and one interrupt IN per interface. */
static int parse_config(struct usb_device *dev, unsigned total) {
    const uint8_t *data = dev->host->data;
    unsigned cls = 0, interface = 0, protocol = 0, descriptor = 0, seen = 0;
    for (unsigned off = 0; off < total;) {
        const uint8_t *d = data + off;
        if (total - off < 2 || d[0] < 2 || d[0] > total - off) return -1;
        if (d[1] == USB_DT_INTERFACE) {
            if (d[0] < 9) return -1;
            interface = d[2];
            cls = d[3] ? 0 : d[5];
            protocol = d[6] == USB_SUBCLASS_BOOT ? d[7] : 0;
            descriptor = 0;
        } else if (d[1] == 0x21 && cls == USB_CLASS_HID) {
            if (d[0] < 6 || 6u + 3u * d[5] > d[0]) return -1;
            for (unsigned j = 0; j < d[5]; j++)
                if (d[6 + 3*j] == 0x22) descriptor = d[7 + 3*j] | (d[8 + 3*j] << 8);
        } else if (d[1] == USB_DT_ENDPOINT && (cls == USB_CLASS_HID || cls == 9)) {
            if (d[0] < 7) return -1;
            if ((d[2] & 0x80) && (d[3] & 3) == 3) {
                unsigned number = d[2] & 15u, mps = d[4] | (d[5] << 8);
                unsigned limit = dev->speed == USB_HIGH ? USB_HID_MAX_REPORT_BYTES :
                                 dev->speed == USB_LOW ? 8u : 64u;
                if (!number || (d[2] & 0x70) || !d[6] || !mps || mps > limit ||
                    (seen & (1u << number)) || (dev->speed == USB_HIGH && d[6] > 16)) return -1;
                struct usb_pipe *p = new_pipe(dev);
                if (!p) return -1;
                seen |= 1u << number;
                p->interface = interface;
                p->protocol = protocol;
                p->descriptor = descriptor;
                p->hub = cls == 9;
                p->number = number;
                p->mps = mps;
                unsigned frames = d[6];
                p->mask = 1;
                if (dev->speed == USB_HIGH) {
                    unsigned microframes = 1u << (d[6] - 1u);
                    frames = microframes / 8;
                    for (unsigned j = microframes; j < 8; j += microframes) p->mask |= 1u << j;
                }
                p->period = 1;
                while (p->period < 32 && 2u * p->period <= frames) p->period *= 2;
                cls = 0;
            }
        }
        off += d[0];
    }
    return seen != 0;
}

static int hub_feature(unsigned slot, unsigned port, unsigned feature, bool set) {
    return control(slot, 0x23, set ? 3 : 1, feature, port, 0, NULL);
}
static bool setup_hub(unsigned slot) {
    struct usb_device *dev = &devices[slot];
    uint8_t *data = dev->host->data;
    if (dev->depth >= MAX_DEPTH || control(slot, 0xa0, 6, 0x2900, 0, 7, data) != 7 ||
        data[1] != 0x29 || !data[2] || data[2] > USB_PORTS) return false;
    dev->ports = data[2];
    unsigned settle = 20u + data[5] * 2u;
    for (unsigned port = 1; port <= dev->ports; port++)
        if (hub_feature(slot, port, 8, true) < 0) return false;
    dev->scan = 1;
    return pit_delay_ms(settle);
}

static bool configure(unsigned slot) {
    struct usb_device *dev = &devices[slot];
    struct usb_host *h = dev->host;
    uint8_t *data = h->data;
    dev->mps = dev->speed == USB_HIGH ? 64 : 8;
    if (control(slot, 0x80, 6, 0x100, 0, 8, data) != 8 || data[0] < 18 || data[1] != USB_DT_DEVICE)
        return false;
    unsigned mps = data[7];
    if ((mps != 8 && mps != 16 && mps != 32 && mps != 64) ||
        (dev->speed != USB_FULL && dev->mps != mps)) return false;
    dev->mps = mps;
    if (control(slot, 0, USB_REQ_SET_ADDR, slot, 0, 0, NULL) < 0 || !pit_delay_ms(2)) return false;
    dev->address = slot;
    if (control(slot, 0x80, 6, 0x100, 0, 18, data) != 18 || data[1] != USB_DT_DEVICE || !data[17] ||
        control(slot, 0x80, 6, 0x200, 0, 9, data) != 9 || data[1] != USB_DT_CONFIG) return false;
    unsigned total = data[2] | (data[3] << 8);
    if (total < 9 || total > USB_PAGE || control(slot, 0x80, 6, 0x200, 0, total, data) != (int)total ||
        data[0] < 9 || data[1] != USB_DT_CONFIG || (data[2] | (unsigned)data[3] << 8) != total ||
        !data[5]) return false;
    int found = parse_config(dev, total);
    /* Leave non-input devices addressed, without configuring or resetting
     * them on every poll. Never recycle their live bus address. */
    if (found <= 0) return found == 0;
    if (control(slot, 0, USB_REQ_SET_CONFIG, data[5], 0, 0, NULL) < 0) return false;
    for (unsigned i = 0; i < USB_PIPES && h->running; i++) {
        struct usb_pipe *p = h->pipes[i];
        if (!p || p->dev != dev) continue;
        if (p->hub) {
            if (dev->ports || !setup_hub(slot)) return false;
        } else if (!usb_hid_configure(&p->hid, p->protocol, p->interface, p->descriptor,
                                     p->mps, slot, control, data)) {
            release_pipe(p);
        }
    }
    return h->running;
}

static bool attach(struct usb_host *h, unsigned parent, unsigned port, enum usb_speed speed) {
    unsigned slot = 1;
    while (slot <= MAX_DEVICES && devices[slot].host) slot++;
    if (slot > MAX_DEVICES) return false;
    struct usb_device *dev = &devices[slot];
    *dev = (struct usb_device){.host = h, .parent = parent, .port = port, .speed = speed};
    if (parent) {
        struct usb_device *hub = &devices[parent];
        dev->depth = hub->depth + 1;
        if (speed != USB_HIGH) {
            dev->tt_address = hub->speed == USB_HIGH ? parent : hub->tt_address;
            dev->tt_port = hub->speed == USB_HIGH ? port : hub->tt_port;
        }
    }
    if (configure(slot)) return true;
    dbg_warn_kv(h->ops->name, "enumeration failed on port", port);
    dbg_warn_kv(h->ops->name, "last request/value", ((uint32_t)h->setup.bRequest << 16) | h->setup.wValue);
    detach(slot);
    return false;
}

/* Detach before reusing an address. Quiescing only the periodic schedule
 * leaves EP0 usable for port resets, descriptor reads and clear-halt. */
static bool pause_pipes(struct usb_host *h) {
    /* A transaction error may already have removed the last pipe before
     * its connection change arrives. Every pause still needs a restart. */
    if (!h->paused && !h->ops->pause(h)) {
        h->error = "periodic schedule did not stop";
        h->running = 0;
        return false;
    }
    h->paused = 1;
    h->dirty = 1;
    return true;
}

static void scan_hub(unsigned slot) {
    struct usb_device *hub = &devices[slot];
    struct usb_host *h = hub->host;
    uint8_t *data = h->data;
    bool retry = hub->poll_hub;
    hub->scan = 0;
    for (unsigned port = 1; port <= hub->ports && h->running; port++) {
        if (control(slot, 0xa3, 0, 0, port, 4, data) != 4) { retry = true; break; }
        unsigned status = data[0] | (data[1] << 8), changes = data[2];
        unsigned old = child(h, slot, port);
        if (old && ((status & 3) != 3 || (changes & 1))) {
            if (!pause_pipes(h)) return;
            detach(old);
            old = 0;
        }
        for (unsigned bit = 0; bit < 5; bit++)
            if (changes & (1u << bit)) (void)hub_feature(slot, port, 16 + bit, false);
        if (!(status & 1) || (status & 8) || old) continue;
        if (!pit_delay_ms(100) || hub_feature(slot, port, 4, true) < 0) { retry = true; continue; }
        bool ready = false;
        for (unsigned i = 0; i < 50; i++) {
            if (!pit_delay_ms(10) || control(slot, 0xa3, 0, 0, port, 4, data) != 4) break;
            status = data[0] | (data[1] << 8);
            if (!(status & 1)) break;
            if ((status & 0x12) == 2) { ready = true; break; }
        }
        (void)hub_feature(slot, port, 20, false);
        enum usb_speed speed = status & 0x200 ? USB_LOW : status & 0x400 ? USB_HIGH : USB_FULL;
        if (!ready || !pit_delay_ms(10) || !attach(h, slot, port, speed)) {
            (void)hub_feature(slot, port, 1, false);
            retry = true;
        }
    }
    hub->retry_scan = retry ? elapsed + 1000 : 0;
}

static void scan_ports(struct usb_host *h) {
    for (unsigned port = 0; port < h->ports && h->running; port++) {
        unsigned status = h->ops->port(h, port), old = child(h, 0, port);
        if ((status & USB_CHANGED) || !(status & USB_CONNECTED) || (old && !(status & USB_ENABLED))) {
            if (old) {
                if (!pause_pipes(h)) return;
                detach(old);
            }
            old = 0;
            h->retry[port] = 0;
        }
        if (!h->running || old || !(status & USB_CONNECTED) ||
            (h->retry[port] && (int32_t)(elapsed - h->retry[port]) < 0)) continue;
        h->retry[port] = elapsed + 5000;
        if (!pit_delay_ms(100)) continue;
        status = h->ops->port(h, port);
        if (!(status & USB_CONNECTED) || (status & USB_CHANGED)) { h->retry[port] = 0; continue; }
        enum usb_speed speed = h->ops->reset(h, port);
        if (speed == USB_ROUTED) continue;
        if (!speed || !pit_delay_ms(10) || !attach(h, 0, port, speed)) h->ops->disable(h, port);
    }
    for (unsigned depth = 0; depth < MAX_DEPTH && h->running; depth++)
        for (unsigned i = 1; i <= MAX_DEVICES && h->running; i++) {
            struct usb_device *hub = &devices[i];
            if (hub->host != h || hub->depth != depth || !hub->ports) continue;
            if (hub->scan || (hub->retry_scan && (int32_t)(elapsed - hub->retry_scan) >= 0))
                scan_hub(i);
        }
}

/* No control transfers, topology work or waiting in the timer interrupt. */
static void service(struct usb_host *h, uint32_t ms) {
    for (unsigned i = 0; i < USB_PIPES; i++) {
        struct usb_pipe *p = h->pipes[i];
        if (!p || !p->scheduled || p->recover) continue;
        int n = h->ops->complete(h, i);
        if (n != USB_PENDING) {
            if (n < 0 || n > p->mps) { p->recover = 1; continue; }
            dma_barrier();
            if (p->hub) p->dev->scan = 1;
            else usb_hid_report(&p->hid, h->report[i], n);
            p->errors = 0;
            p->toggle ^= 1;
            h->ops->arm(h, i);
        }
        if (ms && !p->hub) usb_hid_tick(&p->hid, ms);
    }
}

static void update_host(struct usb_host *h, bool scan) {
    if (!h->ops->healthy(h)) {
        h->error = "controller halted or host system error";
        h->running = 0;
    }
    if (h->running) service(h, 0);
    if (h->running && scan) scan_ports(h);
    for (unsigned i = 0; i < USB_PIPES && h->running; i++) {
        struct usb_pipe *p = h->pipes[i];
        if (!p || !p->recover) continue;
        if (!pause_pipes(h)) break;
        if (!p->hub) usb_hid_release(&p->hid);
        p->scheduled = 0;
        if (++p->errors > 3 || control(p->dev->address, 2, 1, 0, 0x80 | p->number, 0, NULL) < 0) {
            /* Fall back to port polling when change notifications fail.
             * Downstream addresses remain live until a real disconnect. */
            if (p->hub) {
                p->dev->poll_hub = p->dev->scan = 1;
            }
            release_pipe(p);
            continue;
        }
        if (p->hub) p->dev->scan = 1;
        p->toggle = p->recover = 0;
    }
    if (h->running && h->dirty) {
        if (pause_pipes(h) && !h->ops->schedule(h)) {
            h->error = "periodic schedule did not start";
            h->running = 0;
        }
        h->dirty = h->paused = 0;
    }
    for (unsigned i = 0; i < USB_PIPES && h->running; i++) {
        struct usb_pipe *p = h->pipes[i];
        if (!p) continue;
        if (!p->scheduled) {
            p->scheduled = 1;
            if (p->hub) dbg_info_kv(h->ops->name, "hub ports", p->dev->ports);
            if (p->hid.has_keyboard) dbg_info(h->ops->name, "keyboard ready");
            if (p->hid.has_mouse) dbg_info(h->ops->name, "mouse ready");
        }
        uint8_t leds = keyboard_get_leds();
        if (p->hid.has_keyboard && !p->leds_disabled && p->leds != leds) {
            int sent = usb_hid_set_leds(&p->hid, leds, p->interface, p->dev->address, control, h->data);
            if (sent < 0) p->leds_disabled = 1;
            else if (sent) dbg_info_kv(h->ops->name, "keyboard LEDs", leds);
            p->leds = leds;
        }
    }
    if (!h->running) {
        if (!h->error) h->error = "control transfer DMA recovery failed";
        dbg_warn(h->ops->name, h->error);
        for (unsigned slot = 1; slot <= MAX_DEVICES; slot++)
            if (devices[slot].host == h) detach(slot);
    }
}

static bool map_registers(struct usb_host *h) {
    uint32_t bar = h->pci->bar[0];
    if ((bar & 7) != 0 && ((bar & 7) != 4 || h->pci->bar[1])) return false;
    h->base = bar & ~15u;
    if (h->base < LINUX_LIMIT || h->base > UINT32_MAX - 0x200) return false;
#ifdef AG_NATIVE64
    return paging_map_mmio64(h->base, 512);
#else
    uint32_t page = h->base & ~4095u;
    for (;;) {
        page_map(kernel_pd, page, page, PAGE_WRITE | PAGE_PWT | PAGE_PCD);
        if (page_get_phys(kernel_pd, page) != page) return false;
        if (h->base + 0x1ff - page < USB_PAGE) break;
        page += USB_PAGE;
    }
    paging_switch_directory(kernel_pd);
    return true;
#endif
}

static void start_host(struct pci_device *pci, const struct usb_host_ops *ops) {
    if (host_count == MAX_HOSTS) { dbg_warn("usb", "legacy controller limit reached"); return; }
    struct usb_host *h = &hosts[host_count++];
    h->ops = ops;
    h->pci = pci;
    if (ops != &uhci_ops && !map_registers(h)) {
        h->error = "invalid or inaccessible MMIO BAR";
        dbg_warn(ops->name, h->error);
        return;
    }
    h->dma = pmm_alloc_page();
    h->frames = pmm_alloc_page();
    h->data = pmm_alloc_page();
    h->report = pmm_alloc_page();
    if (!h->dma || !h->frames || !h->data || !h->report) {
        if (h->dma) pmm_free_frame(phys(h->dma));
        if (h->frames) pmm_free_frame(phys(h->frames));
        if (h->data) pmm_free_frame(phys(h->data));
        if (h->report) pmm_free_frame(phys(h->report));
        h->error = "out of USB DMA pages";
        dbg_warn(ops->name, h->error);
        return;
    }
    memset(h->dma, 0, USB_PAGE);
    memset(h->frames, 0, USB_PAGE);
    pci_enable_device(pci);
    if (!ops->init(h)) {
        if (!h->error) h->error = "USB controller initialization failed";
        dbg_warn(ops->name, h->error);
        return;
    }
    dbg_info(ops->name, "controller running");
    h->running = 1;
    update_host(h, true);
}

void usb_init(void) {
    pci_init();
    have_xhci = pci_find_class_progif(PCI_CLASS_SERIAL, 3, 0x30) != NULL;
    if (have_xhci) xhci_init();
    /* EHCI owns shared ports first, then routes FS/LS to its companions.
     * All companion functions must be scanned, including ports 3-6. */
    static const struct usb_host_ops *const drivers[] = {&ehci_ops, &uhci_ops, &ohci_ops};
    for (unsigned i = 0; i < sizeof(drivers) / sizeof(*drivers); i++) {
        const struct usb_host_ops *ops = drivers[i];
        for (struct pci_device *p = pci_find_class_progif(PCI_CLASS_SERIAL, 3, ops->prog_if); p; p = p->next)
            if (p->class_code == PCI_CLASS_SERIAL && p->subclass == 3 && p->prog_if == ops->prog_if)
                start_host(p, ops);
    }
    next_scan = 100;
}

void usb_tick(uint32_t ms) {
    elapsed += ms;
    if (busy) return;
    if (have_xhci) xhci_tick(ms);
    for (unsigned i = 0; i < host_count; i++) if (hosts[i].running) service(&hosts[i], ms);
}

void usb_poll(void) {
    if (busy) return;
    busy = true;
    if (have_xhci) xhci_poll();
    bool scan = (int32_t)(elapsed - next_scan) >= 0;
    if (scan) next_scan = elapsed + 100;
    for (unsigned i = 0; i < host_count; i++) if (hosts[i].running) update_host(&hosts[i], scan);
    busy = false;
}

void usb_input_status(struct usb_input_status *s) {
    if (!s) return;
    xhci_input_status(s);
    for (unsigned i = 0; i < host_count; i++) {
        struct usb_host *h = &hosts[i];
        if (!h->running) continue;
        if (!s->running) {
            *s = (struct usb_input_status){.running = 1,
                .pci_id = h->pci->vendor_id | ((uint32_t)h->pci->device_id << 16),
                .mmio_low = h->ops == &uhci_ops ? 0 : h->pci->bar[0] & ~15u};
        }
        if (h->ops == &ehci_ops) s->ehci++;
        if (h->ops == &ohci_ops) s->ohci++;
        if (h->ops == &uhci_ops) s->uhci++;
        for (unsigned j = 0; j < USB_PIPES; j++) {
            struct usb_pipe *p = h->pipes[j];
            if (!p || !p->scheduled || p->hub) continue;
            s->keyboards += !!p->hid.has_keyboard;
            s->mice += !!p->hid.has_mouse;
        }
    }
    if (!s->running && !have_xhci) {
        s->error = "no USB PCI controller";
        if (!host_count) return;
        const struct usb_host *h = &hosts[0];
        s->error = h->error;
        s->error_detail = h->pci->bar[h->ops == &uhci_ops ? 4 : 0];
        s->pci_id = h->pci->vendor_id | ((uint32_t)h->pci->device_id << 16);
        if (h->ops != &uhci_ops) {
            s->mmio_low = h->pci->bar[0] & ~15u;
            if ((h->pci->bar[0] & 6u) == 4u) s->mmio_high = h->pci->bar[1];
        }
    }
}

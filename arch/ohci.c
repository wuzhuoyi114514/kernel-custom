/* OpenHCI 1.0. The HCCA interrupt table and the controller's done list are
 * shared by all endpoints. Never recycle a TD before it reaches DoneHead. */
#include "usb_legacy.h"

#define CONTROL 0x04
#define COMMAND 0x08
#define STATUS 0x0c
#define INTR_DISABLE 0x14
#define HCCA 0x18
#define CONTROL_HEAD 0x20
#define CONTROL_CURRENT 0x24
#define FM_INTERVAL 0x34
#define PERIODIC_START 0x40
#define RH_DESC 0x48
#define RH_STATUS 0x50
#define PORT(i) (0x54 + (i) * 4)
#define PLE (1u << 2)
#define CLE (1u << 4)
#define OPERATIONAL (2u << 6)
#define IR (1u << 8)
#define WDH 2u
#define UE (1u << 4)
#define SKIP (1u << 14)
#define LOW (1u << 13)
#define TD_PENDING (15u << 28)
#define ROUND (1u << 18)
#define OUT (1u << 19)
#define IN (2u << 19)
#define DATA0 (2u << 24)
#define DATA1 (3u << 24)

struct ohci_ed { uint32_t flags, tail, head, next; } __attribute__((aligned(16)));
struct ohci_td { uint32_t flags, cbp, next, end; } __attribute__((aligned(16)));
struct ohci_dma {
    struct ohci_ed control, ed[USB_PIPES];
    struct ohci_td request[4], td[USB_PIPES][2];
    uint32_t done, control_done;
    uint8_t current[USB_PIPES];
};
_Static_assert(sizeof(struct ohci_dma) <= USB_PAGE, "OHCI descriptors exceed DMA page");

static bool healthy(struct usb_host *h) {
    return !(reg_read(h, STATUS) & UE) && (reg_read(h, CONTROL) & 0xc0) == OPERATIONAL;
}
static bool init(struct usb_host *h) {
    if ((reg_read(h, 0) & 0xff) != 0x10) return false;
    if (reg_read(h, CONTROL) & IR) {
        reg_write(h, COMMAND, 8); /* OwnershipChangeRequest */
        if (!usb_reg_wait(h, CONTROL, IR, 0, 500)) {
            h->error = "OHCI firmware ownership handoff failed";
            return false;
        }
    }
    reg_write(h, INTR_DISABLE, UINT32_MAX);
    reg_write(h, CONTROL, 0);
    if (!pit_delay_ms(50)) return false;
    reg_write(h, COMMAND, 1);
    if (!usb_reg_wait(h, COMMAND, 1, 0, 100)) return false;
    reg_write(h, INTR_DISABLE, UINT32_MAX);
    reg_write(h, STATUS, UINT32_MAX);
    struct ohci_dma *d = h->dma;
    d->control.flags = SKIP;
    reg_write(h, HCCA, phys(h->frames));
    reg_write(h, CONTROL_HEAD, phys(&d->control));
    uint32_t interval = 11999, fsmps = (interval - 210) * 6 / 7;
    uint32_t fit = (reg_read(h, FM_INTERVAL) ^ (1u << 31)) & (1u << 31);
    reg_write(h, FM_INTERVAL, fit | (fsmps << 16) | interval);
    reg_write(h, PERIODIC_START, interval * 9 / 10);
    reg_write(h, CONTROL, OPERATIONAL | CLE | 3u);
    uint32_t desc = reg_read(h, RH_DESC);
    h->ports = desc & 255;
    if (!h->ports || h->ports > USB_PORTS) return false;
    reg_write(h, RH_STATUS, 1u << 16); /* global power */
    for (unsigned i = 0; i < h->ports; i++) reg_write(h, PORT(i), 1u << 8);
    return pit_delay_ms((desc >> 24) * 2 + 20) && healthy(h);
}
static uint32_t port_status(struct usb_host *h, unsigned port) {
    uint32_t v = reg_read(h, PORT(port));
    if (v & 0x1f0000u) reg_write(h, PORT(port), v & 0x1f0000u);
    return (v & 1) | ((v >> 15) & USB_CHANGED) | ((v & 2) << 1);
}
static void disable(struct usb_host *h, unsigned port) {
    reg_write(h, PORT(port), 1); /* ClearPortEnable */
}
static enum usb_speed reset(struct usb_host *h, unsigned port) {
    reg_write(h, PORT(port), 1u << 4);
    if (!usb_reg_wait(h, PORT(port), 0x13, 3, 200)) return USB_NONE;
    reg_write(h, PORT(port), 1u << 20);
    return reg_read(h, PORT(port)) & (1u << 9) ? USB_LOW : USB_FULL;
}

static uint32_t endpoint(struct usb_device *dev, unsigned number, unsigned mps) {
    return dev->address | (number << 7) | (mps << 16) | (dev->speed == USB_LOW ? LOW : 0);
}
static void fill(struct ohci_td *td, uint32_t flags, void *buffer, unsigned size, struct ohci_td *next) {
    td->flags = TD_PENDING | flags;
    td->cbp = phys(buffer);
    td->end = size ? phys(buffer) + size - 1u : 0;
    td->next = phys(next);
}
static void harvest(struct usb_host *h) {
    if (!(reg_read(h, STATUS) & WDH)) return;
    struct ohci_dma *d = h->dma;
    volatile uint32_t *head = &h->frames[0x84 / 4];
    uint32_t entry = *head & ~15u;
    *head = 0;
    dma_barrier();
    /* HC overwrites NextTD to chain retired descriptors in reverse order. */
    for (unsigned n = 0; entry && n < USB_PIPES + 3; n++) {
        if (entry >= phys(d->request) && entry < phys(d->request + 3))
            d->control_done |= 1u << ((entry - phys(d->request)) / sizeof(struct ohci_td));
        else if (entry >= phys(d->td) && entry < phys(d->td + USB_PIPES))
            d->done |= 1u << ((entry - phys(d->td)) / sizeof(d->td[0]));
        else break;
        entry = ((volatile struct ohci_td *)(uintptr_t)entry)->next & ~15u;
    }
    reg_write(h, STATUS, WDH);
}
static int transferred(volatile struct ohci_td *td, uint32_t length) {
    if (td->flags >> 28) return -1;
    if (!td->cbp) return length;
    unsigned remaining = td->end - td->cbp + 1u;
    return remaining <= length ? (int)(length - remaining) : -1;
}
static int control(struct usb_device *dev) {
    struct usb_host *h = dev->host;
    struct ohci_dma *d = h->dma;
    struct ohci_td *td = d->request;
    unsigned bytes = h->setup.wLength, last = bytes ? 2 : 1;
    bool in = h->setup.bmRequestType & 0x80;
    d->control_done = 0;
    fill(td, DATA0, &h->setup, 8, td + 1);
    if (bytes) fill(td + 1, DATA1 | (in ? IN | ROUND : OUT), h->data, bytes, td + 2);
    fill(td + last, DATA1 | (in && bytes ? OUT : IN), NULL, 0, td + last + 1);
    d->control.tail = phys(td + last + 1);
    d->control.head = phys(td);
    dma_barrier();
    d->control.flags = endpoint(dev, 0, dev->mps);
    dma_barrier();
    reg_write(h, COMMAND, 2); /* ControlListFilled */
    for (unsigned ms = 0; ms < 500; ms++) {
        harvest(h);
        if (d->control_done & (1u << last)) {
            d->control.flags = SKIP;
            if (transferred(td + last, 0) < 0 || transferred(td, 8) != 8) return -1;
            return bytes ? transferred(td + 1, bytes) : 0;
        }
        if ((d->control.head & 1) || !pit_delay_ms(1)) break;
    }
    /* A failed TD halts this ED. Disable the list and drain delayed done
     * writebacks before reusing the control TDs after a STALL or timeout. */
    d->control.flags = SKIP;
    uint32_t state = reg_read(h, CONTROL);
    reg_write(h, CONTROL, state & ~CLE);
    if (!pit_delay_ms(2) || !healthy(h)) { h->running = 0; return -1; }
    reg_write(h, CONTROL_CURRENT, 0);
    harvest(h);
    if (!pit_delay_ms(2)) { h->running = 0; return -1; }
    harvest(h);
    reg_write(h, CONTROL, state);
    return -1;
}

static bool pause_periodic(struct usb_host *h) {
    reg_write(h, CONTROL, reg_read(h, CONTROL) & ~PLE);
    if (!pit_delay_ms(2) || !healthy(h)) return false;
    harvest(h);
    if (!pit_delay_ms(2)) return false;
    harvest(h);
    return true;
}
static int complete(struct usb_host *h, unsigned i) {
    struct ohci_dma *d = h->dma;
    harvest(h);
    if (!(d->done & (1u << i))) return USB_PENDING;
    d->done &= ~(1u << i);
    return transferred(&d->td[i][d->current[i]], h->pipes[i]->mps);
}
static void arm(struct usb_host *h, unsigned i) {
    struct ohci_dma *d = h->dma;
    unsigned current = d->current[i] ^= 1;
    struct ohci_td *td = &d->td[i][current], *dummy = &d->td[i][!current];
    /* The previous dummy is now the active TD. The ED carry bit advances
     * automatically on successful packets. Publish the new tail last. */
    fill(td, IN | ROUND, h->report[i], h->pipes[i]->mps, dummy);
    dma_barrier();
    d->ed[i].tail = phys(dummy);
}
static bool schedule(struct usb_host *h) {
    struct ohci_dma *d = h->dma;
    usb_periodic_links(h, 32, phys(d->ed), sizeof(d->ed[0]), 0, 0);
    for (unsigned i = 0; i < USB_PIPES; i++) {
        struct usb_pipe *p = h->pipes[i];
        if (!p) continue;
        struct ohci_ed *ed = &d->ed[i];
        ed->next = p->link;
        if (p->scheduled) continue;
        d->done &= ~(1u << i);
        d->current[i] = 1;
        ed->flags = endpoint(p->dev, p->number, p->mps) | (2u << 11);
        ed->head = phys(&d->td[i][0]);
        arm(h, i);
    }
    dma_barrier();
    reg_write(h, CONTROL, reg_read(h, CONTROL) | PLE);
    return true;
}
const struct usb_host_ops ohci_ops = {
    .name = "ohci", .prog_if = 0x10, .init = init, .healthy = healthy,
    .port = port_status, .reset = reset, .disable = disable, .control = control,
    .pause = pause_periodic, .schedule = schedule, .complete = complete, .arm = arm,
};

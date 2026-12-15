/* EHCI 1.0. Control transfers use the asynchronous list. HID and hub IN
 * endpoints use the periodic list, with a transaction translator when a
 * full/low-speed device is behind a high-speed hub. */
#include "usb_legacy.h"
#include "string.h"

#define CMD 0x00
#define STS 0x04
#define INTR 0x08
#define SEGMENT 0x10
#define PERIODIC 0x14
#define ASYNC 0x18
#define CONFIGFLAG 0x40
#define PORT(i) (0x44 + (i) * 4)
#define RUN 1u
#define RESET 2u
#define PSE (1u << 4)
#define ASE (1u << 5)
#define HALT (1u << 12)
#define PSS (1u << 14)
#define ASS (1u << 15)
#define PORT_CHANGE 0x2au
#define PORT_PE 4u
#define PORT_RESET (1u << 8)
#define PORT_POWER (1u << 12)
#define PORT_OWNER (1u << 13)
#define TERM 1u
#define QH 2u
#define ACTIVE (1u << 7)
#define ERRORS 0x7cu
#define PID_IN (1u << 8)
#define PID_SETUP (2u << 8)
#define DATA1 (1u << 31)
#define DTC (1u << 14)
#define HEAD (1u << 15)
#define CONTROL_EP (1u << 27)
#define MULT_ONE (1u << 30)

/* Include the high buffer words even on 32-bit controllers. Each buffer
 * lives within one page. The unused buffer addresses stay zero. */
struct ehci_qtd { uint32_t next, alt, token, page[5], high[5]; } __attribute__((aligned(32)));
struct ehci_qh {
    uint32_t link, endpoint, caps, current;
    uint32_t next, alt, token, page[5], high[5];
} __attribute__((aligned(32)));
struct ehci_dma {
    struct ehci_qh control, qh[USB_PIPES];
    struct ehci_qtd request[3], td[USB_PIPES];
};
_Static_assert(sizeof(struct ehci_dma) <= USB_PAGE, "EHCI descriptors exceed DMA page");

static bool take_ownership(struct pci_device *p, uint32_t offset) {
    for (unsigned hop = 0; offset && hop < 48; hop++) {
        if (offset < 0x40 || offset > 0xfc || (offset & 3)) return false;
        uint32_t v = pci_read_config_dword(p->bus, p->dev, p->func, offset);
        if (v == UINT32_MAX) return false;
        if ((v & 255) == 1) {
            if (offset > 0xf8) return false;
            pci_write_config_byte(p->bus, p->dev, p->func, offset + 3, 1);
            for (unsigned ms = 0; pci_read_config_byte(p->bus, p->dev, p->func, offset + 2) & 1; ms++)
                if (ms >= 1000 || !pit_delay_ms(1)) return false;
            pci_write_config_dword(p->bus, p->dev, p->func, offset + 4, 0);
            return true;
        }
        offset = (v >> 8) & 255;
    }
    return !offset;
}
static bool healthy(struct usb_host *h) {
    return !(reg_read(h, STS) & (HALT | (1u << 4)));
}
static bool init(struct usb_host *h) {
    unsigned length = reg_read(h, 0) & 255;
    uint32_t params = reg_read(h, 4), caps = reg_read(h, 8);
    if (length < 0x10 || (length & 3) || params == UINT32_MAX || !(params & 15)) return false;
    if (!take_ownership(h->pci, (caps >> 8) & 255)) {
        h->error = "EHCI firmware ownership handoff failed";
        return false;
    }
    h->ports = params & 15;
    h->companions = (params >> 12) & 15;
    h->base += length;
    reg_write(h, INTR, 0);
    reg_write(h, CMD, 0);
    if (!usb_reg_wait(h, STS, HALT, HALT, 100)) return false;
    reg_write(h, CMD, RESET);
    if (!usb_reg_wait(h, CMD, RESET, 0, 500)) return false;
    reg_write(h, STS, 0x3f);
    if (caps & 1) reg_write(h, SEGMENT, 0);
    for (unsigned i = 0; i < 1024; i++) h->frames[i] = TERM;
    reg_write(h, PERIODIC, phys(h->frames));
    reg_write(h, CMD, RUN | (8u << 16));
    if (!usb_reg_wait(h, STS, HALT, 0, 100)) return false;
    reg_write(h, CONFIGFLAG, 1);
    if (!pit_delay_ms(10)) return false;
    if (params & 16)
        for (unsigned i = 0; i < h->ports; i++) reg_write(h, PORT(i), PORT_POWER);
    return pit_delay_ms(20) && healthy(h);
}
static uint32_t port_status(struct usb_host *h, unsigned port) {
    uint32_t v = reg_read(h, PORT(port));
    if (v & PORT_CHANGE) reg_write(h, PORT(port), v);
    if (v & PORT_OWNER) return 0;
    return v & 7u;
}
static void disable(struct usb_host *h, unsigned port) {
    reg_write(h, PORT(port), reg_read(h, PORT(port)) & ~(PORT_PE | PORT_CHANGE | PORT_RESET));
}
static enum usb_speed route(struct usb_host *h, unsigned port) {
    if (!h->companions) return USB_NONE;
    reg_write(h, PORT(port), PORT_POWER | PORT_OWNER);
    dbg_info_kv("ehci", "routed to companion port", port + 1);
    return USB_ROUTED;
}
static enum usb_speed reset(struct usb_host *h, unsigned port) {
    uint32_t reg = PORT(port), v = reg_read(h, reg);
    if ((v & 0xc00) == 0x400) return route(h, port); /* K-state, low speed */
    reg_write(h, reg, PORT_POWER | PORT_RESET);
    if (!pit_delay_ms(50)) return USB_NONE;
    reg_write(h, reg, PORT_POWER);
    if (!usb_reg_wait(h, reg, PORT_RESET, 0, 100) || !pit_delay_ms(2)) return USB_NONE;
    v = reg_read(h, reg);
    if (!(v & 1)) return USB_NONE;
    return v & PORT_PE ? USB_HIGH : route(h, port);
}

static void endpoint(struct ehci_qh *qh, struct usb_device *dev, unsigned ep, unsigned mps) {
    unsigned speed = dev->speed == USB_HIGH ? 2 : dev->speed == USB_LOW ? 1 : 0;
    qh->endpoint = dev->address | (ep << 8) | (speed << 12) | DTC | (mps << 16);
    qh->caps = MULT_ONE | ((uint32_t)dev->tt_address << 16) | ((uint32_t)dev->tt_port << 23);
    qh->alt = TERM;
}
static void fill(volatile struct ehci_qtd *td, uint32_t flags, void *data, unsigned bytes, uint32_t next) {
    td->next = td->alt = next;
    td->page[0] = phys(data);
    td->token = flags | (bytes << 16) | (3u << 10) | ACTIVE;
}
static int control(struct usb_device *dev) {
    struct usb_host *h = dev->host;
    struct ehci_dma *d = h->dma;
    struct ehci_qh *qh = &d->control;
    volatile struct ehci_qtd *td = d->request;
    unsigned bytes = h->setup.wLength;
    bool in = h->setup.bmRequestType & 0x80;
    memset(qh, 0, sizeof(*qh));
    memset(d->request, 0, sizeof(d->request));
    endpoint(qh, dev, 0, dev->mps);
    qh->link = phys(qh) | QH;
    qh->endpoint |= HEAD | (4u << 28);
    if (dev->speed != USB_HIGH) qh->endpoint |= CONTROL_EP;
    fill(td, PID_SETUP, &h->setup, 8, phys(td + (bytes ? 1 : 2)));
    if (bytes) fill(td + 1, DATA1 | (in ? PID_IN : 0), h->data, bytes, phys(td + 2));
    fill(td + 2, DATA1 | (in && bytes ? 0 : PID_IN), NULL, 0, TERM);
    qh->next = phys(td);
    dma_barrier();
    reg_write(h, ASYNC, phys(qh));
    reg_write(h, CMD, reg_read(h, CMD) | ASE);
    for (unsigned ms = 0; ms < 500; ms++) {
        if (!(td[2].token & ACTIVE) || ((td[0].token | td[1].token) & ERRORS)) break;
        if (!pit_delay_ms(1)) break;
    }
    /* Disable and wait for the hardware acknowledgement even on timeout.
     * No qTD or buffer reuse if the controller cannot relinquish the list. */
    reg_write(h, CMD, reg_read(h, CMD) & ~ASE);
    if (!usb_reg_wait(h, STS, ASS, 0, 100)) { h->running = 0; return -1; }
    dma_barrier();
    if ((td[0].token | td[1].token | td[2].token) & (ACTIVE | ERRORS)) return -1;
    unsigned remaining = (td[1].token >> 16) & 0x7fff;
    return remaining > bytes ? -1 : (int)(bytes - remaining);
}

static bool pause_periodic(struct usb_host *h) {
    reg_write(h, CMD, reg_read(h, CMD) & ~PSE);
    return usb_reg_wait(h, STS, PSS, 0, 100);
}
static int complete(struct usb_host *h, unsigned i) {
    volatile struct ehci_dma *d = h->dma;
    uint32_t token = d->td[i].token;
    if (token & ACTIVE) return USB_PENDING;
    if (token & ERRORS) return -1;
    return h->pipes[i]->mps - (int)((token >> 16) & 0x7fff);
}
static void arm(struct usb_host *h, unsigned i) {
    volatile struct ehci_dma *d = h->dma;
    struct usb_pipe *p = h->pipes[i];
    fill(&d->td[i], PID_IN | (p->toggle ? DATA1 : 0), h->report[i], p->mps, TERM);
    dma_barrier();
    d->qh[i].next = phys(&d->td[i]);
}
static bool schedule(struct usb_host *h) {
    struct ehci_dma *d = h->dma;
    usb_periodic_links(h, 1024, phys(d->qh), sizeof(d->qh[0]), QH, TERM);
    for (unsigned i = 0; i < USB_PIPES; i++) {
        struct usb_pipe *p = h->pipes[i];
        if (!p) continue;
        struct ehci_qh *qh = &d->qh[i];
        if (!p->scheduled) {
            memset(qh, 0, sizeof(*qh));
            endpoint(qh, p->dev, p->number, p->mps);
            /* Split IN: start in microframe 0, complete in 2, 3 or 4. */
            qh->caps |= p->dev->speed == USB_HIGH ? p->mask : 0x1c01;
            arm(h, i);
        }
        qh->link = p->link;
    }
    dma_barrier();
    reg_write(h, CMD, reg_read(h, CMD) | PSE);
    return usb_reg_wait(h, STS, PSS, PSS, 100);
}
const struct usb_host_ops ehci_ops = {
    .name = "ehci", .prog_if = 0x20, .init = init, .healthy = healthy,
    .port = port_status, .reset = reset, .disable = disable, .control = control,
    .pause = pause_periodic, .schedule = schedule, .complete = complete, .arm = arm,
};

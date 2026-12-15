/* UHCI 1.1. Each interrupt pipe has a persistent QH and IN TD. The last
 * QH in every frame is reserved for synchronous control packets. */
#include "usb_legacy.h"

#define CMD 0x00
#define STS 0x02
#define INTR 0x04
#define FRNUM 0x06
#define BASE 0x08
#define SOFMOD 0x0c
#define PORT(i) (0x10 + 2 * (i))
#define RUN 0xc1u /* configure flag, 64-byte max packet, run */
#define HALTED 0x20u
#define PORT_RESET (1u << 9)
#define PORT_LOW (1u << 8)
#define PORT_PE 4u
#define PORT_CHANGE 0x0au
#define TERM 1u
#define QH 2u
#define TD_ACTIVE (1u << 23)
#define TD_LOW (1u << 26)
#define TD_ERRORS (0x3bu << 17) /* STALL, DBE, babble, CRC, bit stuffing (exclude NAK) */
#define SETUP 0x2du
#define IN 0x69u
#define OUT 0xe1u

struct uhci_qh { uint32_t next, element, reserved[2]; } __attribute__((aligned(16)));
struct uhci_td { uint32_t next, status, token, buffer; } __attribute__((aligned(16)));
struct uhci_dma {
    struct uhci_qh control, qh[USB_PIPES];
    struct uhci_td packet, td[USB_PIPES];
};
_Static_assert(sizeof(struct uhci_dma) <= USB_PAGE, "UHCI descriptors exceed DMA page");

static bool healthy(struct usb_host *h) {
    return !(inw(h->base + STS) & (HALTED | 0x18u));
}
static bool wait_frames(struct usb_host *h) {
    uint16_t start = inw(h->base + FRNUM);
    for (unsigned i = 0; i < 10; i++) {
        if (!pit_delay_ms(1)) break;
        if (((inw(h->base + FRNUM) - start) & 0x7ffu) >= 2) return true;
    }
    return false;
}
static bool init(struct usb_host *h) {
    struct pci_device *p = h->pci;
    uint32_t bar = p->bar[4];
    if (!(bar & 1) || bar > 0xffffu || !(bar & 0xffe0u)) {
        h->error = "invalid UHCI I/O BAR";
        return false;
    }
    h->base = bar & 0xffe0u;
    /* USBLEGSUP: clear legacy keyboard traps and pending SMI status. */
    pci_write_config_word(p->bus, p->dev, p->func, 0xc0, 0x8f00);
    outw(h->base + CMD, 0);
    if (!pit_delay_ms(2)) return false;
    outw(h->base + CMD, 2);
    for (unsigned i = 0; inw(h->base + CMD) & 2; i++)
        if (i >= 100 || !pit_delay_ms(1)) return false;
    struct uhci_dma *d = h->dma;
    d->control.next = d->control.element = TERM;
    for (unsigned i = 0; i < 1024; i++) h->frames[i] = phys(&d->control) | QH;
    outw(h->base + INTR, 0);
    outw(h->base + STS, 0x1f);
    outl(h->base + BASE, phys(h->frames));
    outw(h->base + FRNUM, 0);
    outb(h->base + SOFMOD, 0x40);
    outw(h->base + CMD, RUN);
    h->ports = 2;
    return wait_frames(h) && healthy(h);
}

static uint32_t port_status(struct usb_host *h, unsigned port) {
    uint16_t reg = h->base + PORT(port), v = inw(reg);
    if (v == 0xffff) return 0;
    if (v & PORT_CHANGE) outw(reg, v & (PORT_PE | PORT_CHANGE));
    return v & 7u; /* CCS, CSC and PE match the common flags. */
}
static void disable(struct usb_host *h, unsigned port) {
    outw(h->base + PORT(port), 0);
}
static enum usb_speed reset(struct usb_host *h, unsigned port) {
    uint16_t reg = h->base + PORT(port);
    outw(reg, PORT_RESET);
    if (!pit_delay_ms(50)) return USB_NONE;
    outw(reg, 0);
    if (!pit_delay_ms(2)) return USB_NONE;
    for (unsigned i = 0; i < 10; i++) {
        outw(reg, PORT_PE | PORT_CHANGE);
        if (!pit_delay_ms(2)) break;
        uint16_t v = inw(reg);
        if (!(v & 1)) break;
        if (v & PORT_PE) return v & PORT_LOW ? USB_LOW : USB_FULL;
    }
    return USB_NONE;
}

static void submit(volatile struct uhci_qh *qh, volatile struct uhci_td *td,
                   struct usb_device *dev, unsigned ep, uint32_t pid, unsigned toggle,
                   unsigned bytes, void *buffer) {
    td->next = TERM;
    td->token = ((bytes - 1u) << 21) | (toggle << 19) | (ep << 15) | (dev->address << 8) | pid;
    td->buffer = phys(buffer);
    td->status = (3u << 27) | TD_ACTIVE | (dev->speed == USB_LOW ? TD_LOW : 0) | 0x7ffu;
    dma_barrier();
    qh->element = phys(td);
}
static int result(volatile struct uhci_qh *qh, volatile struct uhci_td *td) {
    uint32_t status = td->status;
    if (status & TD_ACTIVE) return USB_PENDING;
    if (status & TD_ERRORS) return -1;
    if (!(qh->element & TERM)) return USB_PENDING;
    return (status + 1u) & 0x7ffu;
}
static int packet(struct usb_device *dev, unsigned pid, unsigned toggle, unsigned bytes,
                  void *buffer, unsigned *budget) {
    struct usb_host *h = dev->host;
    volatile struct uhci_dma *d = h->dma;
    submit(&d->control, &d->packet, dev, 0, pid, toggle, bytes, buffer);
    while (*budget) {
        int n = result(&d->control, &d->packet);
        if (n >= 0) return n;
        if (n != USB_PENDING || !pit_delay_ms(1)) break;
        --*budget;
    }
    d->control.element = TERM;
    if (!wait_frames(h)) h->running = 0;
    return -1;
}
static int control(struct usb_device *dev) {
    struct usb_host *h = dev->host;
    unsigned bytes = h->setup.wLength, actual = 0, toggle = 1, budget = 1000;
    bool in = h->setup.bmRequestType & 0x80;
    if (packet(dev, SETUP, 0, 8, &h->setup, &budget) != 8) return -1;
    /* UHCI TDs describe individual transactions, not whole descriptors. */
    while (actual < bytes) {
        unsigned take = bytes - actual;
        if (take > dev->mps) take = dev->mps;
        int n = packet(dev, in ? IN : OUT, toggle, take, h->data + actual, &budget);
        if (n < 0 || (unsigned)n > take || (!in && (unsigned)n != take)) return -1;
        actual += n;
        if ((unsigned)n < take) break;
        toggle ^= 1;
    }
    if (packet(dev, in && bytes ? OUT : IN, 1, 0, NULL, &budget) != 0) return -1;
    return actual;
}

static bool pause_periodic(struct usb_host *h) {
    struct uhci_dma *d = h->dma;
    for (unsigned i = 0; i < 1024; i++) h->frames[i] = phys(&d->control) | QH;
    dma_barrier();
    return wait_frames(h);
}
static int complete(struct usb_host *h, unsigned i) {
    volatile struct uhci_dma *d = h->dma;
    return result(&d->qh[i], &d->td[i]);
}
static void arm(struct usb_host *h, unsigned i) {
    volatile struct uhci_dma *d = h->dma;
    struct usb_pipe *p = h->pipes[i];
    submit(&d->qh[i], &d->td[i], p->dev, p->number, IN, p->toggle, p->mps, h->report[i]);
}
static bool schedule(struct usb_host *h) {
    struct uhci_dma *d = h->dma;
    /* Halt before publishing new frame heads, so no half-built QH is visible. */
    outw(h->base + CMD, 0);
    for (unsigned i = 0; !(inw(h->base + STS) & HALTED); i++)
        if (i >= 10 || !pit_delay_ms(1)) return false;
    usb_periodic_links(h, 1024, phys(d->qh), sizeof(d->qh[0]), QH, phys(&d->control) | QH);
    for (unsigned i = 0; i < USB_PIPES; i++) {
        struct usb_pipe *p = h->pipes[i];
        if (!p) continue;
        d->qh[i].next = p->link;
        if (!p->scheduled) arm(h, i);
    }
    dma_barrier();
    outw(h->base + CMD, RUN);
    return wait_frames(h) && healthy(h);
}
const struct usb_host_ops uhci_ops = {
    .name = "uhci", .prog_if = 0, .init = init, .healthy = healthy,
    .port = port_status, .reset = reset, .disable = disable, .control = control,
    .pause = pause_periodic, .schedule = schedule, .complete = complete, .arm = arm,
};

/*
 * arch/usb.c - minimal EHCI (USB 2.0) host controller driver.
 *
 * NOTE: this is an UNTESTED prototype. The register/structure layouts follow
 * the EHCI 1.0 specification. Validate it under QEMU with a passed-through USB
 * device (e.g. -device usb-kbd or -device usb-storage). The kernel is
 * identity-mapped, so CPU virtual addresses == physical addresses and can be
 * handed directly to the controller as DMA addresses.
 */

#include <stdint.h>
#include <stddef.h>
#include "string.h"
#include "usb.h"
#include "pci.h"
#include "memory.h"
#include "debug.h"
#include "io.h"
#include "apic.h"

/* ---- EHCI register offsets (relative to the operational base) ---- */
#define EHCI_USBCMD        0x00
#define EHCI_USBSTS        0x04
#define EHCI_USBINTR       0x08
#define EHCI_FRINDEX       0x0C
#define EHCI_PERIODICLIST  0x14
#define EHCI_ASYNCLISTADDR 0x18
#define EHCI_PORTSC(i)     (0x44 + (i) * 4)

/* USBCMD bits */
#define EHCI_CMD_RUN     (1u << 0)
#define EHCI_CMD_HCRESET (1u << 1)
#define EHCI_CMD_PSE     (1u << 4)
#define EHCI_CMD_ASE     (1u << 5)

/* USBSTS bits */
#define EHCI_STS_INT     (1u << 0)
#define EHCI_STS_PCD     (1u << 2)
#define EHCI_STS_HALTED  (1u << 12)
#define EHCI_STS_ASS     (1u << 15)

/* PORTSC bits */
#define EHCI_PORT_CC      (1u << 0)   /* current connect status */
#define EHCI_PORT_ENABLE  (1u << 2)   /* port enabled */
#define EHCI_PORT_RESET   (1u << 8)   /* port reset */
#define EHCI_PORT_POWER   (1u << 12)  /* port power */
#define EHCI_PORT_SPEED   (3u << 18)  /* port speed field */

/* qTD / QH link pointer bits */
#define EHCI_PTR_TERMINATE (1u << 0)          /* T bit */
#define EHCI_PTR_TYPE_QH   (1u << 1)          /* type = 01 (QH) */

/* qTD token bits */
#define EHCI_TD_ACTIVE   (1u << 0)
#define EHCI_TD_HALTED   (1u << 1)
#define EHCI_TD_DBE      (1u << 2)
#define EHCI_TD_BABBLE   (1u << 3)
#define EHCI_TD_XACT     (1u << 4)
#define EHCI_TD_PID_OUT  (0u << 8)
#define EHCI_TD_PID_IN   (1u << 8)
#define EHCI_TD_PID_SETUP (2u << 8)
#define EHCI_TD_CERR(x)  (((x) & 3u) << 10)
#define EHCI_TD_IOC      (1u << 15)
#define EHCI_TD_DT       (1u << 31)   /* data toggle */

/* Endpoint speed encodings (QH endpoint characteristics) */
#define EHCI_EPS_FULL  0u
#define EHCI_EPS_LOW   1u
#define EHCI_EPS_HIGH  2u

struct ehci_qtd {
    uint32_t next;     /* bit0 T, bits 4:1 type (00), addr bits 31:5 */
    uint32_t alt_next; /* terminate when unused */
    uint32_t token;    /* status / pid / length */
    uint32_t buf[5];   /* buffer page pointers */
} __attribute__((aligned(32)));

struct ehci_qh {
    uint32_t horiz_link;  /* next QH in schedule */
    uint32_t ep_char;     /* endpoint characteristics */
    uint32_t ep_cap;      /* endpoint capabilities */
    uint32_t cur_qtd;     /* overlay: current qTD */
    uint32_t next_qtd;    /* overlay: next qTD */
    uint32_t alt_qtd;     /* overlay: alternate next qTD */
    uint32_t token;       /* overlay: token */
    uint32_t buf[5];      /* overlay: buffer pointers */
} __attribute__((aligned(32)));

static uintptr_t g_cap;   /* capability register base (identity-mapped) */
static uintptr_t g_op;    /* operational register base */
static uint32_t  g_nports;

static struct ehci_qh  g_qh       __attribute__((aligned(32)));
static struct ehci_qtd g_setup_td  __attribute__((aligned(32)));
static struct ehci_qtd g_data_td   __attribute__((aligned(32)));
static struct ehci_qtd g_status_td __attribute__((aligned(32)));
static uint8_t g_setup_buf[8]  __attribute__((aligned(16)));
static uint8_t g_enum_buf[64] __attribute__((aligned(16)));

static inline uint32_t ehci_rd(uint32_t reg)
{
    return *(volatile uint32_t *)(g_op + reg);
}

static inline void ehci_wr(uint32_t reg, uint32_t v)
{
    *(volatile uint32_t *)(g_op + reg) = v;
}

static inline uint8_t ehci_rd8(uint32_t reg)
{
    return *(volatile uint8_t *)(g_cap + reg);
}

static void ehci_delay(volatile uint32_t ticks)
{
    while (ticks--) {
        __asm__ __volatile__("" ::: "memory");
    }
}

/* Build a qTD that points at a single contiguous buffer. */
static void ehci_fill_qtd(struct ehci_qtd *td, uint32_t token,
                          const void *buf, uint32_t next)
{
    td->next = next;
    td->alt_next = EHCI_PTR_TERMINATE;
    td->token = token;
    td->buf[0] = (uint32_t)(uintptr_t)buf;
    td->buf[1] = 0;
    td->buf[2] = 0;
    td->buf[3] = 0;
    td->buf[4] = 0;
}

/*
 * Perform a control transfer to endpoint 0 of device `dev`.
 * Returns 0 on success, negative on error.
 */
static int ehci_control(uint8_t dev, uint8_t eps, uint16_t mps,
                        const struct usb_setup_packet *setup,
                        void *data, uint16_t datalen, int data_in)
{
    uint32_t setup_td_phys = (uint32_t)(uintptr_t)&g_setup_td;
    uint32_t data_td_phys  = (uint32_t)(uintptr_t)&g_data_td;
    uint32_t status_td_phys = (uint32_t)(uintptr_t)&g_status_td;
    uint32_t qh_phys = (uint32_t)(uintptr_t)&g_qh;

    memcpy(g_setup_buf, setup, sizeof(*setup));

    /* Endpoint characteristics: device address, ep0, speed, control endpoint. */
    g_qh.ep_char = ((uint32_t)dev << 25) |
                   ((uint32_t)0 << 20) |
                   ((uint32_t)eps << 18) |
                   (1u << 16) |   /* head of reclamation list */
                   (1u << 15) |   /* control endpoint */
                   ((uint32_t)mps << 1);
    g_qh.ep_cap = 0; /* high-speed, no split transactions */

    /* SETUP stage: 8 bytes, data toggle 0. */
    ehci_fill_qtd(&g_setup_td,
                  EHCI_TD_ACTIVE | EHCI_TD_PID_SETUP | EHCI_TD_CERR(3) |
                  (8u << 16),
                  g_setup_buf,
                  datalen ? data_td_phys : status_td_phys);

    /* DATA stage (optional). */
    if (datalen) {
        uint32_t pid = data_in ? EHCI_TD_PID_IN : EHCI_TD_PID_OUT;
        ehci_fill_qtd(&g_data_td,
                      EHCI_TD_ACTIVE | pid | EHCI_TD_CERR(3) | EHCI_TD_DT |
                      ((uint32_t)datalen << 16),
                      data,
                      status_td_phys);
    }

    /* STATUS stage: always a DATA1 packet, opposite direction of data stage. */
    uint32_t status_pid = datalen
        ? (data_in ? EHCI_TD_PID_OUT : EHCI_TD_PID_IN)
        : EHCI_TD_PID_IN;
    ehci_fill_qtd(&g_status_td,
                  EHCI_TD_ACTIVE | status_pid | EHCI_TD_CERR(3) | EHCI_TD_DT |
                  EHCI_TD_IOC,
                  NULL,
                  EHCI_PTR_TERMINATE);

    /* Point the QH at the first qTD and clear any stale halt. */
    g_qh.cur_qtd = 0;
    g_qh.next_qtd = setup_td_phys;
    g_qh.alt_qtd = EHCI_PTR_TERMINATE;
    g_qh.token = 0;

    /* Make the QH the only entry in the async schedule (self-linked). */
    g_qh.horiz_link = (qh_phys & ~0x1Fu) | EHCI_PTR_TYPE_QH;

    /* Ensure the async schedule is running. */
    ehci_wr(EHCI_ASYNCLISTADDR, qh_phys);
    ehci_wr(EHCI_USBCMD, ehci_rd(EHCI_USBCMD) | EHCI_CMD_ASE);

    /* Poll for the status qTD to retire. */
    uint32_t tok;
    volatile uint32_t guard = 0;
    do {
        tok = g_status_td.token;
        ehci_delay(100);
    } while ((tok & EHCI_TD_ACTIVE) && guard++ < 200000);

    /* Quiesce the QH so the HC does not re-run stale TDs. */
    g_qh.next_qtd = EHCI_PTR_TERMINATE;

    if (tok & EHCI_TD_ACTIVE) {
    dbg_debug_kv("usb", "xfer timeout", ehci_rd(EHCI_USBSTS));
    dbg_debug_kv("usb", "xfer cmd", ehci_rd(EHCI_USBCMD));
    dbg_debug_kv("usb", "xfer asynclist", ehci_rd(EHCI_ASYNCLISTADDR));
    dbg_debug_kv("usb", "xfer qh_epchar", g_qh.ep_char);
    dbg_debug_kv("usb", "xfer qh_next", g_qh.next_qtd);
    dbg_debug_kv("usb", "xfer setup_tok", g_setup_td.token);
    dbg_debug_kv("usb", "xfer status_tok", g_status_td.token);
    return -1; /* timeout */
    }
    if (tok & (EHCI_TD_HALTED | EHCI_TD_DBE | EHCI_TD_BABBLE | EHCI_TD_XACT)) {
        dbg_debug_kv("usb", "xfer err tok", tok);
        return -2; /* transfer error */
    }
    return 0;
}

static int usb_set_address(uint8_t eps, uint8_t addr)
{
    struct usb_setup_packet req = {
        .bmRequestType = 0x00,
        .bRequest = USB_REQ_SET_ADDR,
        .wValue = addr,
        .wIndex = 0,
        .wLength = 0,
    };
    return ehci_control(0, eps, 8, &req, NULL, 0, 0);
}

static int usb_enumerate_device(uint8_t port, uint8_t eps)
{
    struct usb_setup_packet req;
    uint16_t mps = 8; /* default until we learn wMaxPacketSize0 */
    int rc;

    /* Stage 1: still at the default address 0. Read the first 8 bytes of the
     * device descriptor to learn the control endpoint's max packet size. */
    req.bmRequestType = 0x80;
    req.bRequest = USB_REQ_GET_DESC;
    req.wValue = (USB_DT_DEVICE << 8) | 0;
    req.wIndex = 0;
    req.wLength = 8;
    rc = ehci_control(0, eps, mps, &req, g_enum_buf, 8, 1);
    if (rc != 0) {
        dbg_debug_kv("usb", "enum rd8", (uint32_t)rc);
        return rc;
    }

    struct usb_device_descriptor *d = (struct usb_device_descriptor *)g_enum_buf;
    if (d->bLength >= 8 && d->bMaxPacketSize0)
        mps = d->bMaxPacketSize0;

    /* Assign address 1, then talk to the device at its new address. */
    rc = usb_set_address(eps, 1);
    if (rc != 0) {
        dbg_debug_kv("usb", "enum setaddr", (uint32_t)rc);
        return rc;
    }
    ehci_delay(10000);

    req.wLength = sizeof(struct usb_device_descriptor);
    if (req.wLength > sizeof(g_enum_buf))
        req.wLength = sizeof(g_enum_buf);
    rc = ehci_control(1, eps, mps, &req, g_enum_buf, req.wLength, 1);
    if (rc != 0) {
        dbg_debug_kv("usb", "enum rdfull", (uint32_t)rc);
        return rc;
    }

    dbg_info("usb", "device enumerated");
    dbg_info_kv("usb", "port", port);
    dbg_info_kv("usb", "idVendor", d->idVendor);
    dbg_info_kv("usb", "idProduct", d->idProduct);
    return 0;
}

void usb_init(void)
{
    g_cap = 0;
    g_op = 0;
    g_nports = 0;

    uhci_init();

    xhci_init();

    struct pci_device *ehci = pci_find_class_progif(0x0C, 0x03, 0x20);
    if (!ehci) {
        dbg_info("usb", "no EHCI controller found");
        return;
    }

    pci_enable_device(ehci);

    uint32_t bar = ehci->bar[0];
    if (!bar)
        bar = ehci->bar[1];
    if (!bar) {
        dbg_warn("usb", "EHCI has no BAR");
        return;
    }

    g_cap = (uintptr_t)(bar & ~0xF);
    uint8_t caplen = ehci_rd8(0);
    g_op = g_cap + caplen;

    /* Reset the controller and wait until it is no longer halted. */
    ehci_wr(EHCI_USBCMD, EHCI_CMD_HCRESET);
    ehci_delay(100000);
    uint32_t guard = 0;
    while ((ehci_rd(EHCI_USBSTS) & EHCI_STS_HALTED) && guard++ < 100000)
        ehci_delay(100);

    uint32_t hcsparams = *(volatile uint32_t *)(g_cap + 4);
    g_nports = hcsparams & 0xF;
    dbg_debug_kv("usb", "ports", g_nports);

    /* Program the periodic list base (unused but must be valid) and clear
     * interrupts, then start the schedule. */
    ehci_wr(EHCI_PERIODICLIST, 0);
    ehci_wr(EHCI_USBINTR, 0);
    ehci_wr(EHCI_USBCMD, EHCI_CMD_RUN | EHCI_CMD_ASE);

    for (uint32_t i = 0; i < g_nports; i++) {
        uint32_t sc = ehci_rd(EHCI_PORTSC(i));
        if (!(sc & EHCI_PORT_CC))
            continue;

        ehci_wr(EHCI_PORTSC(i), sc | EHCI_PORT_POWER);
        ehci_delay(10000);

        /* Reset the port. */
        ehci_wr(EHCI_PORTSC(i), (sc | EHCI_PORT_POWER | EHCI_PORT_RESET));
        ehci_delay(50000);
        ehci_wr(EHCI_PORTSC(i), (sc | EHCI_PORT_POWER) & ~EHCI_PORT_RESET);

        /* Wait for the port to become enabled. */
        volatile uint32_t pg = 0;
        uint32_t en = 0;
        do {
            en = ehci_rd(EHCI_PORTSC(i));
            ehci_delay(1000);
        } while (!(en & EHCI_PORT_ENABLE) && pg++ < 100000);

        if (!(en & EHCI_PORT_ENABLE)) {
            dbg_debug_kv("usb", "port no enable", i);
            continue;
        }

        dbg_debug_kv("usb", "portsc", en);

        uint8_t eps = EHCI_EPS_FULL;
        uint32_t speed = (en & EHCI_PORT_SPEED) >> 18;
        if (speed == 2)
            eps = EHCI_EPS_HIGH;
        dbg_debug_kv("usb", "eps", eps);

        dbg_debug_kv("usb", "port enabled", i);
        /* Only high-speed devices are driven directly by EHCI; full/low-speed
         * ports are handed to the companion (UHCI) controller. */
        if (eps == EHCI_EPS_HIGH)
            usb_enumerate_device((uint8_t)i, eps);
    }
}

static void ehci_poll(void);

void usb_poll(void)
{
    ehci_poll();
    uhci_poll();
    xhci_poll();
}

static void ehci_poll(void)
{
    if (!g_op)
        return;

    uint32_t sts = ehci_rd(EHCI_USBSTS);
    if (sts & (EHCI_STS_INT | EHCI_STS_PCD)) {
        ehci_wr(EHCI_USBSTS, sts); /* clear status bits */
        for (uint32_t i = 0; i < g_nports; i++) {
            uint32_t sc = ehci_rd(EHCI_PORTSC(i));
            if (sc & EHCI_PORT_CC)
                usb_enumerate_device((uint8_t)i, EHCI_EPS_HIGH);
        }
    }
}

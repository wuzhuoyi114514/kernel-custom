/*
 * arch/uhci.c - minimal UHCI (USB 1.1) host controller driver.
 *
 * Handles full/low-speed devices (the USB keyboard, mouse, ...). The kernel is
 * identity-mapped, so CPU virtual addresses double as the physical DMA addresses
 * the controller needs. Bit/field layouts follow the UHCI spec (OSDev).
 */

#include <stdint.h>
#include <stddef.h>
#include "string.h"
#include "usb.h"
#include "mouse.h"
#include "pci.h"
#include "memory.h"
#include "debug.h"
#include "io.h"
#include "apic.h"

/* ---- UHCI register offsets (I/O mapped, at PCI BAR4) ---- */
#define UHCI_USBCMD    0x00
#define UHCI_USBSTS    0x02
#define UHCI_USBINTR   0x04
#define UHCI_FRNUM     0x06
#define UHCI_FRBASEADD 0x08
#define UHCI_SOFMOD    0x0C
#define UHCI_PORTSC(n) (0x10 + (n) * 2)

/* USBCMD */
#define UHCI_CMD_RUN      (1u << 0)
#define UHCI_CMD_HCRESET  (1u << 1)
/* USBSTS (write-1-to-clear) */
#define UHCI_STS_USBINT   (1u << 0)
#define UHCI_STS_ERR      (1u << 1)
#define UHCI_STS_PCD      (1u << 2)
#define UHCI_STS_HCHALTED (1u << 5)
/* PORTSC */
#define UHCI_PORT_CCS   (1u << 0)
#define UHCI_PORT_CSC   (1u << 1)
#define UHCI_PORT_PED   (1u << 2)
#define UHCI_PORT_PEC   (1u << 3)
#define UHCI_PORT_LSDA  (1u << 8)  /* low-speed device attached */
#define UHCI_PORT_RESET (1u << 9)
#define UHCI_PORT_SUSP  (1u << 12)
#define UHCI_PORT_RWC   (UHCI_PORT_CSC | UHCI_PORT_PEC)

/* TD link pointer bits */
#define UHCI_TD_TERM   (1u << 0)  /* terminate */
#define UHCI_TD_QH     (1u << 1)  /* points to QH (0 = TD) */
#define UHCI_TD_DEPTH  (1u << 2)  /* depth-first */

/* TD control/status bits */
#define UHCI_TD_ACTIVE  (1u << 23)
#define UHCI_TD_IOC     (1u << 24)
#define UHCI_TD_LOW     (1u << 26)
#define UHCI_TD_SPD     (1u << 29)
#define UHCI_TD_NAK     (1u << 19)
#define UHCI_TD_STALL   (1u << 22)
#define UHCI_TD_BABBLE  (1u << 20)
#define UHCI_TD_DBE     (1u << 21)
#define UHCI_TD_CRC     (1u << 18)
#define UHCI_TD_BITSTUF (1u << 17)
#define UHCI_TD_ERR     (UHCI_TD_STALL | UHCI_TD_BABBLE | UHCI_TD_DBE | \
                         UHCI_TD_CRC | UHCI_TD_BITSTUF)

/* TD token PID codes (USB packet IDs). */
#define UHCI_PID_SETUP 0x2D
#define UHCI_PID_OUT   0xE1
#define UHCI_PID_IN    0x69

struct uhci_td {
    uint32_t link;   /* next TD/QH (16-byte aligned) */
    uint32_t cs;     /* control/status */
    uint32_t token;  /* packet header */
    uint32_t buf;    /* data buffer (physical) */
} __attribute__((aligned(16)));

struct uhci_qh {
    uint32_t link;    /* horizontal link (to next QH) */
    uint32_t element; /* vertical link (to first TD) */
    uint32_t ep_char; /* endpoint characteristics (for periodic/interrupt) */
    uint32_t ep_ptr;  /* endpoint pointer */
} __attribute__((aligned(16)));

static uint16_t g_io;
static volatile struct uhci_qh  g_async_qh __attribute__((aligned(16)));
static volatile struct uhci_td  g_td[4]     __attribute__((aligned(16)));
static uint32_t g_frame[1024]      __attribute__((aligned(4096)));

static uint8_t  g_next_dev_addr = 1;

/* Enumerated HID keyboard state. */
static int      g_kb_configured;
static uint8_t  g_kb_addr;
static uint8_t  g_kb_ep;
static uint8_t  g_kb_mps;
static uint8_t  g_kb_lowspeed;
static uint8_t  g_kb_toggle;
static uint8_t  g_report[8];
static uint8_t  g_prev_report[8];
static uint16_t g_key_hold[256];
static uint16_t g_key_repeat[256];

/* Enumerated HID mouse state. */
static int      g_mouse_configured;
static uint8_t  g_mouse_addr;
static uint8_t  g_mouse_ep;
static uint8_t  g_mouse_mps;
static uint8_t  g_mouse_lowspeed;
static uint8_t  g_mouse_toggle;
static uint8_t  g_mouse_report[4];

#define KEY_REPEAT_INITIAL 50 /* ~500 ms @ 100 Hz */
#define KEY_REPEAT_RATE    5  /* ~50 ms @ 100 Hz */

static inline int key_in_report(const uint8_t *rep, uint8_t k)
{
    for (int i = 2; i < 8; i++)
        if (rep[i] == k)
            return 1;
    return 0;
}

static inline void uhci_delay(volatile uint32_t ticks)
{
    while (ticks--) {
        __asm__ __volatile__("" ::: "memory");
    }
}

static void uhci_td_init(volatile struct uhci_td *td, uint32_t pid, uint8_t addr,
                         uint8_t ep, uint8_t toggle, uint16_t len,
                         const void *buf, uint32_t link, int lowspeed)
{
    td->link = link;
    td->cs = (3u << 27) | UHCI_TD_ACTIVE | (lowspeed ? UHCI_TD_LOW : 0);
    uint32_t ml = (len == 0) ? 0x7FFu : (uint32_t)(len - 1);
    td->token = (ml << 21) | ((uint32_t)toggle << 19) |
                ((uint32_t)ep << 15) | ((uint32_t)addr << 8) | pid;
    td->buf = (uint32_t)(uintptr_t)buf;
}

/* Run a control transfer (SETUP -> DATA -> STATUS) to endpoint 0. */
static int uhci_control(uint8_t addr, uint8_t mps,
                        const struct usb_setup_packet *req, void *data,
                        uint16_t len, int data_in, int lowspeed)
{
    volatile struct uhci_td *prev = &g_td[0];
    uhci_td_init(prev, UHCI_PID_SETUP, addr, 0, 0, 8, req,
                 UHCI_TD_TERM, lowspeed);
    int n = 1;

    if (len > 0) {
        volatile struct uhci_td *d = &g_td[n];
        uint32_t pid = data_in ? UHCI_PID_IN : UHCI_PID_OUT;
        uhci_td_init(d, pid, addr, 0, 1, len, data, UHCI_TD_TERM,
                     lowspeed);
        prev->link = ((uint32_t)(uintptr_t)d & ~0xFu) | UHCI_TD_DEPTH;
        prev = d;
        n++;
    }

    volatile struct uhci_td *st = &g_td[n];
    uint32_t stpid = len ? (data_in ? UHCI_PID_OUT : UHCI_PID_IN)
                         : UHCI_PID_IN;
    uhci_td_init(st, stpid, addr, 0, 1, 0, NULL, UHCI_TD_TERM,
                 lowspeed);
    prev->link = ((uint32_t)(uintptr_t)st & ~0xFu) | UHCI_TD_DEPTH;
    prev = st;
    prev->link = UHCI_TD_TERM;
    n++;

    g_async_qh.ep_char = ((uint32_t)(mps & 0x7FF) << 21) |
                         ((uint32_t)(0 & 0x1F) << 11) |
                         ((uint32_t)(addr & 0x7F) << 4);
    g_async_qh.element = (uint32_t)(uintptr_t)&g_td[0];

    uint32_t cs;
    volatile uint32_t guard = 0;
    do {
        cs = st->cs;
        uhci_delay(50);
    } while ((cs & UHCI_TD_ACTIVE) && guard++ < 200000);

    g_async_qh.element = UHCI_TD_TERM;

    if (cs & UHCI_TD_ACTIVE) {
        dbg_debug_kv("usb", "uhci ctl timeout", cs);
        return -1;
    }
    if (cs & UHCI_TD_ERR) {
        dbg_debug_kv("usb", "uhci ctl err", cs);
        return -2;
    }
    (void)mps;
    return 0;
}

/* Modifier bit → PS/2 scancode mapping. Index is the bit position (0–6).
 * Value 0 means "no scancode" (e.g. LGUI/RGUI). The caller sets *e0 accordingly. */
static const struct { uint8_t scancode; int e0; } g_modifier_map[] = {
    { 0x1D, 0 }, /* LCtrl  bit 0 */
    { 0x2A, 0 }, /* LShift bit 1 */
    { 0x38, 0 }, /* LAlt  bit 2 */
    { 0,    0 }, /* LGUI  bit 3 — not supported */
    { 0x1D, 1 }, /* RCtrl bit 4 */
    { 0x36, 0 }, /* RShift bit 5 */
    { 0x38, 1 }, /* RAlt  bit 6 */
};

/* HID Usage Code → PS/2 Set-1 scancode mapping.
 * Index is the HID usage code; 0 means no mapping. */
static const uint8_t g_usage_scancode_map[] = {
    [0x04] = 0x1E, /* a */  [0x05] = 0x30, /* b */  [0x06] = 0x2E, /* c */
    [0x07] = 0x20, /* d */  [0x08] = 0x12, /* e */  [0x09] = 0x21, /* f */
    [0x0A] = 0x22, /* g */  [0x0B] = 0x23, /* h */  [0x0C] = 0x17, /* i */
    [0x0D] = 0x24, /* j */  [0x0E] = 0x25, /* k */  [0x0F] = 0x26, /* l */
    [0x10] = 0x32, /* m */  [0x11] = 0x31, /* n */  [0x12] = 0x18, /* o */
    [0x13] = 0x19, /* p */  [0x14] = 0x10, /* q */  [0x15] = 0x13, /* r */
    [0x16] = 0x1F, /* s */  [0x17] = 0x14, /* t */  [0x18] = 0x16, /* u */
    [0x19] = 0x2F, /* v */  [0x1A] = 0x11, /* w */  [0x1B] = 0x2D, /* x */
    [0x1C] = 0x15, /* y */  [0x1D] = 0x2C, /* z */
    [0x1E] = 0x02, /* 1 */  [0x1F] = 0x03, /* 2 */  [0x20] = 0x04, /* 3 */
    [0x21] = 0x05, /* 4 */  [0x22] = 0x06, /* 5 */  [0x23] = 0x07, /* 6 */
    [0x24] = 0x08, /* 7 */  [0x25] = 0x09, /* 8 */  [0x26] = 0x0A, /* 9 */
    [0x27] = 0x0B, /* 0 */
    [0x28] = 0x1C, /* Enter */     [0x29] = 0x01, /* Esc */
    [0x2A] = 0x0E, /* Backspace */ [0x2B] = 0x0F, /* Tab */
    [0x2C] = 0x39, /* Space */
    [0x2D] = 0x0C, /* - */  [0x2E] = 0x0D, /* = */
    [0x2F] = 0x1A, /* [ */  [0x30] = 0x1B, /* ] */
    [0x31] = 0x2B, /* \ */
    [0x33] = 0x27, /* ; */  [0x34] = 0x28, /* ' */
    [0x35] = 0x29, /* ` */  [0x36] = 0x33, /* , */
    [0x37] = 0x34, /* . */  [0x38] = 0x35, /* / */
    [0x39] = 0x3A, /* CapsLock */
    [0x4C] = 0x53, /* Delete (E0) */
    [0x50] = 0x4B, /* Left  (E0) */
    [0x51] = 0x4D, /* Right (E0) */
    [0x52] = 0x50, /* Down  (E0) */
    [0x53] = 0x48, /* Up    (E0) */
};

/* Look up the PS/2 scancode for a HID modifier bit. Sets *e0 if E0 prefix needed. */
static uint8_t hid_modifier_scancode(uint8_t bit, int *e0)
{
    if (bit >= sizeof(g_modifier_map) / sizeof(g_modifier_map[0])) {
        *e0 = 0;
        return 0;
    }
    *e0 = g_modifier_map[bit].e0;
    return g_modifier_map[bit].scancode;
}

/* Look up the PS/2 scancode for a HID usage code. Sets *e0 if E0 prefix needed. */
static uint8_t hid_usage_scancode(uint8_t usage, int *e0)
{
    *e0 = 0;
    if (usage >= sizeof(g_usage_scancode_map) / sizeof(g_usage_scancode_map[0]))
        return 0;
    uint8_t sc = g_usage_scancode_map[usage];
    if (sc == 0) return 0;
    /* Keys that require E0 prefix have scancode | 0x80 in the old switch;
     * we detect them by checking the original switch logic:
     * Delete(0x4C→0x53), Left(0x50→0x4B), Right(0x51→0x4D),
     * Down(0x52→0x50), Up(0x53→0x48) all need E0. */
    switch (usage) {
        case 0x4C: case 0x50: case 0x51: case 0x52: case 0x53:
            *e0 = 1; break;
        default: break;
    }
    return sc;
}

static void uhci_feed(uint8_t scancode, int e0)
{
    dbg_debug_kv("usb", "scan", scancode);
    if (e0)
        keyboard_feed_scancode(0xE0);
    keyboard_feed_scancode(scancode);
}

static void uhci_process_report(uint8_t *rep)
{
    /* Modifier byte. */
    for (int b = 0; b < 8; b++) {
        uint8_t mask = 1u << b;
        int now = (rep[0] & mask) ? 1 : 0;
        int was = (g_prev_report[0] & mask) ? 1 : 0;
        if (now != was) {
            int e0 = 0;
            uint8_t sc = hid_modifier_scancode(b, &e0);
            if (sc)
                uhci_feed(sc | (now ? 0 : 0x80), e0);
        }
    }

    /* Released keys (in prev but not current). */
    for (int i = 2; i < 8; i++) {
        uint8_t pk = g_prev_report[i];
        if (!pk)
            continue;
        if (!key_in_report(rep, pk)) {
            int e0 = 0;
            uint8_t sc = hid_usage_scancode(pk, &e0);
            if (sc)
                uhci_feed(sc | 0x80, e0);
            g_key_hold[pk] = 0;
            g_key_repeat[pk] = 0;
        }
    }

    /* Current keys. */
    for (int i = 2; i < 8; i++) {
        uint8_t k = rep[i];
        if (!k)
            continue;
        int was = key_in_report(g_prev_report, k);
        if (!was) {
            int e0 = 0;
            uint8_t sc = hid_usage_scancode(k, &e0);
            if (sc)
                uhci_feed(sc, e0);
            g_key_hold[k] = 1;
            g_key_repeat[k] = 0;
        } else {
            g_key_hold[k]++;
            if (g_key_hold[k] == KEY_REPEAT_INITIAL) {
                int e0 = 0;
                uint8_t sc = hid_usage_scancode(k, &e0);
                if (sc)
                    uhci_feed(sc, e0);
                g_key_repeat[k] = g_key_hold[k];
            } else if (g_key_hold[k] > KEY_REPEAT_INITIAL) {
                if ((g_key_hold[k] - g_key_repeat[k]) >= KEY_REPEAT_RATE) {
                    int e0 = 0;
                    uint8_t sc = hid_usage_scancode(k, &e0);
                    if (sc)
                        uhci_feed(sc, e0);
                    g_key_repeat[k] = g_key_hold[k];
                }
            }
        }
    }

    memcpy(g_prev_report, rep, 8);
}

/* Poll the keyboard interrupt endpoint once. */
static void uhci_keyboard_poll(void)
{
    if (!g_kb_configured)
        return;

    volatile struct uhci_td *td = &g_td[0];
    uhci_td_init(td, UHCI_PID_IN, g_kb_addr, g_kb_ep, g_kb_toggle, 8, g_report,
                 UHCI_TD_TERM, g_kb_lowspeed);
    g_async_qh.ep_char = ((uint32_t)(g_kb_mps & 0x7FF) << 21) |
                         ((uint32_t)(g_kb_ep & 0x1F) << 11) |
                         ((uint32_t)(g_kb_addr & 0x7F) << 4);
    g_async_qh.element = (uint32_t)(uintptr_t)td;

    uint32_t cs;
    volatile uint32_t guard = 0;
    do {
        cs = td->cs;
        uhci_delay(50);
    } while ((cs & UHCI_TD_ACTIVE) && !(cs & UHCI_TD_NAK) && guard++ < 3000);

    g_async_qh.element = UHCI_TD_TERM;

    if (cs & UHCI_TD_ACTIVE)
        return; /* still in flight or NAK: no key this poll */
    if (cs & UHCI_TD_ERR) {
        dbg_debug_kv("usb", "uhci kbd err", cs);
        return;
    }

    int got = (cs & 0x7FFu);
    if (got == 0x7FFu)
        got = 0;
    else
        got++;
    if (got > 8)
        got = 8;
    if (got > 0)
        g_kb_toggle ^= 1; /* advance data toggle only when data was received */
    uhci_process_report(g_report);
}

/* Poll the mouse interrupt endpoint once. */
static void uhci_mouse_poll(void)
{
    if (!g_mouse_configured)
        return;

    volatile struct uhci_td *td = &g_td[0];
    uhci_td_init(td, UHCI_PID_IN, g_mouse_addr, g_mouse_ep, g_mouse_toggle, 4,
                 g_mouse_report, UHCI_TD_TERM, g_mouse_lowspeed);
    g_async_qh.ep_char = ((uint32_t)(g_mouse_mps & 0x7FF) << 21) |
                         ((uint32_t)(g_mouse_ep & 0x1F) << 11) |
                         ((uint32_t)(g_mouse_addr & 0x7F) << 4);
    g_async_qh.element = (uint32_t)(uintptr_t)td;

    uint32_t cs;
    volatile uint32_t guard = 0;
    do {
        cs = td->cs;
        uhci_delay(50);
    } while ((cs & UHCI_TD_ACTIVE) && !(cs & UHCI_TD_NAK) && guard++ < 3000);

    g_async_qh.element = UHCI_TD_TERM;

    if (cs & UHCI_TD_ACTIVE)
        return; /* still in flight or NAK: no mouse movement this poll */
    if (cs & UHCI_TD_ERR) {
        dbg_debug_kv("usb", "uhci mouse err", cs);
        return;
    }

    int got = (cs & 0x7FFu);
    if (got == 0x7FFu)
        got = 0;
    else
        got++;
    if (got >= 3) {
        g_mouse_toggle ^= 1; /* advance data toggle only when data was received */
        uint8_t btns = g_mouse_report[0] & 0x07;
        int dx = (int)(int8_t)g_mouse_report[1];
        int dy = (int)(int8_t)g_mouse_report[2];
        mouse_feed_event(dx, dy, btns);
    }
}

static void uhci_enumerate(int lowspeed)
{
    struct usb_setup_packet req;
    uint8_t desc8[8];
    int rc;

    /* Stage 1: GET_DESCRIPTOR(DEVICE, 8) at the default address 0. */
    req.bmRequestType = 0x80;
    req.bRequest = USB_REQ_GET_DESC;
    req.wValue = (USB_DT_DEVICE << 8) | 0;
    req.wIndex = 0;
    req.wLength = 8;
    rc = uhci_control(0, 8, &req, desc8, 8, 1, lowspeed);
    if (rc != 0)
        return;

    /* bMaxPacketSize0 lives at offset 7 of the 8-byte stage-1 descriptor. */
    uint8_t mps = (desc8[0] >= 8 && desc8[7]) ? desc8[7] : 8;

    uint8_t dev_addr = g_next_dev_addr++;

    /* Assign address dev_addr. */
    req.bmRequestType = 0x00;
    req.bRequest = USB_REQ_SET_ADDR;
    req.wValue = dev_addr;
    req.wIndex = 0;
    req.wLength = 0;
    rc = uhci_control(0, 8, &req, NULL, 0, 0, lowspeed);
    if (rc != 0)
        return;
    uhci_delay(10000);

    /* Full device descriptor at the new address. */
    req.bmRequestType = 0x80;
    req.bRequest = USB_REQ_GET_DESC;
    req.wValue = (USB_DT_DEVICE << 8) | 0;
    req.wIndex = 0;
    req.wLength = sizeof(struct usb_device_descriptor);
    uint8_t devbuf[sizeof(struct usb_device_descriptor)];
    rc = uhci_control(dev_addr, mps, &req, devbuf, sizeof(devbuf), 1, lowspeed);
    if (rc != 0)
        return;
    dbg_debug_kv("usb", "uhci idVendor", ((struct usb_device_descriptor *)devbuf)->idVendor);
    dbg_debug_kv("usb", "uhci idProduct", ((struct usb_device_descriptor *)devbuf)->idProduct);

    /* Configuration descriptor (first 9 bytes for the total length). */
    uint8_t cfg9[9];
    req.bmRequestType = 0x80;
    req.bRequest = USB_REQ_GET_DESC;
    req.wValue = (USB_DT_CONFIG << 8) | 0;
    req.wIndex = 0;
    req.wLength = 9;
    rc = uhci_control(dev_addr, mps, &req, cfg9, 9, 1, lowspeed);
    if (rc != 0)
        return;
    uint16_t total = cfg9[2] | (cfg9[3] << 8);
    if (total < 9 || total > 256)
        total = 9;
    uint8_t cfgbuf[256];
    req.wLength = total;
    rc = uhci_control(dev_addr, mps, &req, cfgbuf, total, 1, lowspeed);
    if (rc != 0)
        return;

    /* Walk the descriptor chain looking for boot-protocol keyboard or mouse. */
    uint8_t cur_class = 0, cur_sub = 0, cur_proto = 0, cur_iface = 0;
    uint8_t cfg_value = 0;
    int is_kbd = 0, is_mouse = 0;
    uint8_t ep_addr = 0, ep_mps = 0;
    int p = 0;
    while (p + 1 < total) {
        uint8_t len = cfgbuf[p];
        uint8_t type = cfgbuf[p + 1];
        if (len < 2)
            break;
        if (type == USB_DT_CONFIG) {
            cfg_value = cfgbuf[p + 5];
        } else if (type == USB_DT_INTERFACE) {
            struct usb_interface_descriptor *ifd =
                (struct usb_interface_descriptor *)(cfgbuf + p);
            cur_class = ifd->bInterfaceClass;
            cur_sub = ifd->bInterfaceSubClass;
            cur_proto = ifd->bInterfaceProtocol;
            cur_iface = ifd->bInterfaceNumber;
        } else if (type == USB_DT_ENDPOINT) {
            struct usb_endpoint_descriptor *ed =
                (struct usb_endpoint_descriptor *)(cfgbuf + p);
            if (cur_class == USB_CLASS_HID && cur_sub == 0x01) {
                if ((ed->bmAttributes & 0x03) == 0x03 &&
                    (ed->bEndpointAddress & 0x80)) {
                    if (cur_proto == 0x01 && !g_kb_configured) {
                        ep_addr = ed->bEndpointAddress & 0x0F;
                        ep_mps = ed->wMaxPacketSize & 0x7FF;
                        is_kbd = 1;
                    } else if (cur_proto == 0x02 && !g_mouse_configured) {
                        ep_addr = ed->bEndpointAddress & 0x0F;
                        ep_mps = ed->wMaxPacketSize & 0x7FF;
                        is_mouse = 1;
                    }
                }
            }
        }
        p += len;
    }

    if (!is_kbd && !is_mouse) {
        dbg_info("usb", "uhci: no supported boot HID device found");
        return;
    }

    /* Set configuration and select the boot protocol. */
    req.bmRequestType = 0x00;
    req.bRequest = USB_REQ_SET_CONFIG;
    req.wValue = cfg_value;
    req.wIndex = 0;
    req.wLength = 0;
    rc = uhci_control(dev_addr, mps, &req, NULL, 0, 0, lowspeed);
    if (rc != 0)
        return;

    req.bmRequestType = 0x21; /* class, interface recipient */
    req.bRequest = USB_REQ_SET_PROTOCOL;
    req.wValue = 0; /* boot protocol */
    req.wIndex = cur_iface;
    req.wLength = 0;
    rc = uhci_control(dev_addr, mps, &req, NULL, 0, 0, lowspeed);
    if (rc != 0)
        return;

    if (is_kbd) {
        g_kb_addr = dev_addr;
        g_kb_ep = ep_addr;
        g_kb_mps = ep_mps ? ep_mps : 8;
        g_kb_lowspeed = lowspeed;
        g_kb_toggle = 0;
        g_kb_configured = 1;
        dbg_info("usb", "uhci keyboard ready");
    } else if (is_mouse) {
        g_mouse_addr = dev_addr;
        g_mouse_ep = ep_addr;
        g_mouse_mps = ep_mps ? ep_mps : 4;
        g_mouse_lowspeed = lowspeed;
        g_mouse_toggle = 0;
        g_mouse_configured = 1;
        dbg_info("usb", "uhci mouse ready");
    }
}

static void uhci_port_reset(uint16_t reg)
{
    uint16_t v = inw(reg);
    outw(reg, v | UHCI_PORT_RESET);
    uhci_delay(50000);
    outw(reg, inw(reg) & ~UHCI_PORT_RESET);

    volatile uint32_t guard = 0;
    do {
        v = inw(reg);
        if (v & UHCI_PORT_RWC)
            outw(reg, v | UHCI_PORT_RWC);     /* clear change bits */
        if (!(v & UHCI_PORT_CCS))
            break;                            /* device gone */
        if (v & UHCI_PORT_PED)
            break;                            /* enabled */
        outw(reg, inw(reg) | UHCI_PORT_PED);  /* try to enable */
        uhci_delay(10000);
    } while (guard++ < 100);
}

void uhci_init(void)
{
    struct pci_device *dev = pci_find_class_progif(0x0C, 0x03, 0x00);
    if (!dev) {
        dbg_info("usb", "no UHCI controller found");
        return;
    }

    pci_enable_device(dev);

    uint32_t bar = dev->bar[4];
    if (!(bar & 0x01)) {
        dbg_warn("usb", "UHCI not I/O mapped");
        return;
    }
    g_io = (uint16_t)(bar & ~0x03u);

    /* Disable USB legacy (PS/2 emulation) SMI so the OS owns the device. */
    pci_write_config_word(dev->bus, dev->dev, dev->func, 0xC0, 0x8F00);

    /* Reset the controller. */
    outw(g_io + UHCI_USBCMD, UHCI_CMD_HCRESET);
    volatile uint32_t guard = 0;
    while ((inw(g_io + UHCI_USBCMD) & UHCI_CMD_HCRESET) && guard++ < 100000)
        uhci_delay(100);

    /* Clear status, build frame list pointing at the async QH. */
    outw(g_io + UHCI_USBSTS, 0xFFFF);
    outw(g_io + UHCI_USBINTR, 0);
    g_async_qh.link = UHCI_TD_TERM;
    g_async_qh.element = UHCI_TD_TERM;
    for (int i = 0; i < 1024; i++)
        g_frame[i] = ((uint32_t)(uintptr_t)&g_async_qh & ~0xFu) | UHCI_TD_QH;
    outl(g_io + UHCI_FRBASEADD, (uint32_t)(uintptr_t)g_frame);
    outw(g_io + UHCI_FRNUM, 0);
    outb(g_io + UHCI_SOFMOD, 0x40);

    /* Run. */
    outw(g_io + UHCI_USBCMD, UHCI_CMD_RUN);

    /* Probe ports 0..1. */
    for (int port = 0; port < 2; port++) {
        uint16_t reg = g_io + UHCI_PORTSC(port);
        uint16_t v = inw(reg);
        if (!(v & UHCI_PORT_CCS))
            continue;
        uhci_port_reset(reg);
        v = inw(reg);
        if (!(v & UHCI_PORT_PED)) {
        dbg_debug_kv("usb", "uhci port no enable", port);
            continue;
        }
        int lowspeed = (v & UHCI_PORT_LSDA) ? 1 : 0;
        dbg_debug_kv("usb", "uhci port", port);
        uhci_enumerate(lowspeed);
    }

    dbg_info("usb", "UHCI initialized");
}

void uhci_poll(void)
{
    if (!g_io)
        return;
    if (inw(g_io + UHCI_USBSTS) & (UHCI_STS_USBINT | UHCI_STS_PCD))
        outw(g_io + UHCI_USBSTS, UHCI_STS_USBINT | UHCI_STS_PCD);
    uhci_keyboard_poll();
    uhci_mouse_poll();
}

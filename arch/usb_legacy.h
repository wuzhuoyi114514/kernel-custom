/* Internal USB 1.x/2.0 host interface. All addresses are identity mapped.
 * Only completion and arm run at IRQ time. Never wait for hardware there. */
#ifndef USB_LEGACY_H
#define USB_LEGACY_H

#include "usb.h"
#include "usb_hid.h"
#include "pci.h"
#include "memory.h"
#include "debug.h"
#include "pit.h"

#define USB_PORTS 15u
#define USB_PIPES 16u
#define USB_PAGE 4096u
#define USB_PENDING (-2)
#define USB_CONNECTED 1u
#define USB_CHANGED 2u
#define USB_ENABLED 4u

enum usb_speed { USB_NONE, USB_LOW, USB_FULL, USB_HIGH, USB_ROUTED };
struct usb_host;
struct usb_device {
    struct usb_host *host;
    uint32_t retry_scan;
    uint8_t address, speed, mps, parent, port, depth;
    uint8_t tt_address, tt_port, ports, scan, poll_hub;
};
struct usb_pipe {
    struct usb_device *dev;
    struct usb_hid_state hid;
    uint32_t link;
    uint16_t mps, descriptor;
    uint8_t number, interface, protocol, period, mask, toggle;
    uint8_t hub, scheduled, recover, errors, leds, leds_disabled;
};
struct usb_host_ops {
    const char *name;
    uint8_t prog_if;
    bool (*init)(struct usb_host *host);
    bool (*healthy)(struct usb_host *host);
    uint32_t (*port)(struct usb_host *host, unsigned port);
    enum usb_speed (*reset)(struct usb_host *host, unsigned port);
    void (*disable)(struct usb_host *host, unsigned port);
    int (*control)(struct usb_device *dev);
    bool (*pause)(struct usb_host *host);
    bool (*schedule)(struct usb_host *host);
    int (*complete)(struct usb_host *host, unsigned index);
    void (*arm)(struct usb_host *host, unsigned index);
};
struct usb_host {
    const struct usb_host_ops *ops;
    struct pci_device *pci;
    const char *error;
    uintptr_t base;
    uint8_t ports, running, dirty, paused, companions;
    uint32_t retry[USB_PORTS];
    /* Reserved for this controller's lifetime, including a failed halt. No
     * DMA to the caller's stack or to a different controller's buffers. */
    void *dma;
    uint32_t *frames;
    uint8_t *data;
    uint8_t (*report)[USB_HID_MAX_REPORT_BYTES];
    struct usb_setup_packet setup __attribute__((aligned(16)));
    struct usb_pipe *pipes[USB_PIPES];
};
extern const struct usb_host_ops uhci_ops, ohci_ops, ehci_ops;

static inline uint32_t phys(const volatile void *ptr) { return (uint32_t)(uintptr_t)ptr; }
static inline void dma_barrier(void) { __asm__ volatile("" ::: "memory"); }
static inline uint32_t reg_read(struct usb_host *h, unsigned reg) {
    return *(volatile uint32_t *)(h->base + reg);
}
static inline void reg_write(struct usb_host *h, unsigned reg, uint32_t value) {
    *(volatile uint32_t *)(h->base + reg) = value;
}
bool usb_reg_wait(struct usb_host *h, unsigned reg, uint32_t mask, uint32_t value, unsigned ms);
void usb_periodic_links(struct usb_host *h, unsigned frames, uint32_t first,
                        unsigned stride, uint32_t flags, uint32_t tail);
#endif

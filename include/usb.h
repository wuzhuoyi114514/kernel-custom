#ifndef USB_H
#define USB_H

#include <stdint.h>
#include <stdbool.h>

#define USB_EHCI_CAPLEN    0x00
#define USB_EHCI_HCSPARAMS 0x04
#define USB_EHCI_HCCPARAMS 0x08
#define USB_EHCI_HCSP_PORTROUTE 0x0C
#define USB_EHCI_USBCMD    0x20
#define USB_EHCI_USBSTS    0x24
#define USB_EHCI_USBINTR   0x28
#define USB_EHCI_FRINDEX   0x2C
#define USB_EHCI_CTRLDSSEG 0x30
#define USB_EHCI_PERIODICLISTBASE 0x34
#define USB_EHCI_ASYNCLISTADDR  0x38
#define USB_EHCI_CONFIGFLAG   0x60
#define USB_EHCI_PORTSC(n)   (0x64 + (n) * 4)

#define USB_EHCI_USBCMD_RUN   (1u << 0)
#define USB_EHCI_USBCMD_HCRESET (1u << 1)
#define USB_EHCI_USBCMD_PSE   (1u << 4)
#define USB_EHCI_USBCMD_ASE   (1u << 5)
#define USB_EHCI_USBCMD_IAAD  (1u << 6)

#define USB_EHCI_USBSTS_HALTED (1u << 0)
#define USB_EHCI_USBSTS_HCERR  (1u << 12)
#define USB_EHCI_USBSTS_RECLAM (1u << 13)
#define USB_EHCI_USBSTS_PCD    (1u << 14)

#define USB_EHCI_PORTSC_CONN   (1u << 0)
#define USB_EHCI_PORTSC_ENABLE (1u << 1)
#define USB_EHCI_PORTSC_SUSPEND (1u << 7)
#define USB_EHCI_PORTSC_RESET  (1u << 8)
#define USB_EHCI_PORTSC_POWER  (1u << 12)

#define USB_CLASS_HID       0x03
#define USB_SUBCLASS_BOOT   0x01
#define USB_PROTOCOL_KEYBOARD 0x01
#define USB_PROTOCOL_MOUSE   0x02

#define USB_REQ_GET_DESC    0x06
#define USB_REQ_SET_ADDR    0x05
#define USB_REQ_SET_CONFIG  0x09
#define USB_REQ_GET_CONFIG  0x08
#define USB_REQ_GET_DEV_DESC 0x06
#define USB_REQ_GET_CFG_DESC 0x06
#define USB_REQ_GET_STR_DESC 0x06

#define USB_DT_DEVICE       0x01
#define USB_DT_CONFIG       0x02
#define USB_DT_STRING       0x03
#define USB_DT_INTERFACE    0x04
#define USB_DT_ENDPOINT     0x05

struct usb_device_descriptor {
    uint8_t bLength;
    uint8_t bDescriptorType;
    uint16_t bcdUSB;
    uint8_t bDeviceClass;
    uint8_t bDeviceSubClass;
    uint8_t bDeviceProtocol;
    uint8_t bMaxPacketSize0;
    uint16_t idVendor;
    uint16_t idProduct;
    uint16_t bcdDevice;
    uint8_t iManufacturer;
    uint8_t iProduct;
    uint8_t iSerialNumber;
    uint8_t bNumConfigurations;
} __attribute__((packed));

struct usb_config_descriptor {
    uint8_t bLength;
    uint8_t bDescriptorType;
    uint16_t wTotalLength;
    uint8_t bNumInterfaces;
    uint8_t bConfigurationValue;
    uint8_t iConfiguration;
    uint8_t bmAttributes;
    uint8_t bMaxPower;
} __attribute__((packed));

struct usb_interface_descriptor {
    uint8_t bLength;
    uint8_t bDescriptorType;
    uint8_t bInterfaceNumber;
    uint8_t bAlternateSetting;
    uint8_t bNumEndpoints;
    uint8_t bInterfaceClass;
    uint8_t bInterfaceSubClass;
    uint8_t bInterfaceProtocol;
    uint8_t iInterface;
} __attribute__((packed));

struct usb_endpoint_descriptor {
    uint8_t bLength;
    uint8_t bDescriptorType;
    uint8_t bEndpointAddress;
    uint8_t bmAttributes;
    uint16_t wMaxPacketSize;
    uint8_t bInterval;
} __attribute__((packed));

struct usb_setup_packet {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
} __attribute__((packed));

void usb_init(void);
void usb_poll(void);

void xhci_init(void);
void xhci_poll(void);
/* Bounded IRQ-time event service; topology work stays in xhci_poll. */
void xhci_tick(uint32_t elapsed_ms);
/* Current native xHCI HID interface counts and controller diagnostics.
 * PS/2 input is reported separately by keyboard_get_status(). */
struct usb_input_status {
    uint32_t running, keyboards, mice;
    const char *error;
    uint32_t error_detail, pci_id, mmio_low, mmio_high;
};
void xhci_input_status(struct usb_input_status *status);

/* Feed a PS/2 Set-1 scancode (0xE0 prefix supported) into the keyboard
 * input path, reusing the existing shift/ctrl/alt + ASCII mapping. */
void keyboard_feed_scancode(uint8_t scancode);

/* UHCI (companion) controller driver, used for full/low-speed devices such
 * as the USB keyboard (EHCI routes these to a companion or needs TT). */
void uhci_init(void);
void uhci_poll(void);

#define USB_REQ_SET_PROTOCOL 0x0B
#define USB_DT_CONFIG        0x02

#endif

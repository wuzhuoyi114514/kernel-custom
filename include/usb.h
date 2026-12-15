#ifndef USB_H
#define USB_H

#include <stdint.h>
#include <stdbool.h>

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
void usb_tick(uint32_t elapsed_ms);

void xhci_init(void);
void xhci_poll(void);
/* Bounded IRQ-time event service; topology work stays in xhci_poll. */
void xhci_tick(uint32_t elapsed_ms);
/* Current native USB HID interface counts and controller diagnostics.
 * PS/2 input is reported separately by keyboard_get_status(). */
struct usb_input_status {
    uint32_t running, keyboards, mice;
    const char *error;
    uint32_t error_detail, pci_id, mmio_low, mmio_high;
    uint32_t uhci, ohci, ehci, xhci;
};
void usb_input_status(struct usb_input_status *status);
void xhci_input_status(struct usb_input_status *status);

/* Feed a PS/2 Set-1 scancode (0xE0 prefix supported) into the keyboard
 * input path, reusing the existing shift/ctrl/alt + ASCII mapping. */
void keyboard_feed_scancode(uint8_t scancode);

#endif

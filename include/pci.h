#ifndef PCI_H
#define PCI_H

#include <stdint.h>
#include <stdbool.h>

#define PCI_CONFIG_ADDR   0xCF8
#define PCI_CONFIG_DATA   0xCFC

#define PCI_VENDOR_ID    0x00
#define PCI_DEVICE_ID    0x02
#define PCI_COMMAND      0x04
#define PCI_STATUS       0x06
#define PCI_REVISION_ID  0x08
#define PCI_PROG_IF      0x09
#define PCI_SUBCLASS     0x0A
#define PCI_CLASS        0x0B
#define PCI_CACHE_LINE   0x0C
#define PCI_LATENCY      0x0D
#define PCI_HEADER_TYPE  0x0E
#define PCI_BIST         0x0F
#define PCI_BAR0         0x10
#define PCI_BAR1         0x14
#define PCI_BAR2         0x18
#define PCI_BAR3         0x1C
#define PCI_BAR4         0x20
#define PCI_BAR5         0x24
#define PCI_CAP_PTR      0x34
#define PCI_INT_LINE     0x3C
#define PCI_INT_PIN      0x3D

#define PCI_COMMAND_IO     (1u << 0)
#define PCI_COMMAND_MEM    (1u << 1)
#define PCI_COMMAND_BUS    (1u << 2)
#define PCI_COMMAND_PAR    (1u << 4)
#define PCI_COMMAND_SERR   (1u << 8)
#define PCI_COMMAND_INT    (1u << 10)

#define PCI_HEADER_TYPE_NORMAL   0x00
#define PCI_HEADER_TYPE_BRIDGE   0x01
#define PCI_HEADER_TYPE_CARDBUS  0x02

#define PCI_CLASS_MASS_STORAGE   0x01
#define PCI_CLASS_NETWORK        0x02
#define PCI_CLASS_DISPLAY        0x03
#define PCI_CLASS_MULTIMEDIA     0x04
#define PCI_CLASS_MEMORY        0x05
#define PCI_CLASS_BRIDGE        0x06
#define PCI_CLASS_COMMUNICATION  0x07
#define PCI_CLASS_SYSTEM        0x08
#define PCI_CLASS_INPUT         0x09
#define PCI_CLASS_SERIAL        0x0C
#define PCI_CLASS_WIRELESS      0x0D
#define PCI_CLASS_INTELLIGENT   0x0E
#define PCI_CLASS_SATELLITE     0x0F
#define PCI_CLASS_CRYPTO        0x10
#define PCI_CLASS_SIGNAL_PROC   0x11
#define PCI_CLASS_HOST          0xFF

struct pci_device {
    uint8_t bus;
    uint8_t dev;
    uint8_t func;
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t class_code;
    uint8_t subclass;
    uint8_t prog_if;
    uint8_t revision;
    uint8_t header_type;
    uint8_t irq_line;
    uint8_t irq_pin;
    uint32_t bar[6];
    struct pci_device *next;
};

void pci_init(void);
struct pci_device *pci_find_device(uint16_t vendor_id, uint16_t device_id);
struct pci_device *pci_find_class(uint8_t class_code, uint8_t subclass);
struct pci_device *pci_find_class_progif(uint8_t class_code, uint8_t subclass,
                                         uint8_t prog_if);
void pci_enable_device(struct pci_device *dev);
uint8_t pci_read_config_byte(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset);
uint16_t pci_read_config_word(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset);
uint32_t pci_read_config_dword(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset);
void pci_write_config_byte(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset, uint8_t val);
void pci_write_config_word(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset, uint16_t val);
void pci_write_config_dword(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset, uint32_t val);

#endif

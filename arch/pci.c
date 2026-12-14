#include <stdint.h>
#include <stddef.h>
#include "string.h"
#include "pci.h"
#include "io.h"
#include "memory.h"
#include "debug.h"

static struct pci_device *g_pci_devices;
static uint32_t g_pci_device_count;
static bool g_pci_initialized = false;

static uint32_t pci_make_addr(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset)
{
    return (1u << 31) | ((uint32_t)bus << 16) | ((uint32_t)dev << 11) |
           ((uint32_t)func << 8) | (offset & 0xFC);
}

uint8_t pci_read_config_byte(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset)
{
    uint32_t addr = pci_make_addr(bus, dev, func, offset);
    outl(PCI_CONFIG_ADDR, addr);
    return (uint8_t)(inl(PCI_CONFIG_DATA) >> ((offset & 3) * 8));
}

uint16_t pci_read_config_word(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset)
{
    uint32_t addr = pci_make_addr(bus, dev, func, offset);
    outl(PCI_CONFIG_ADDR, addr);
    return (uint16_t)(inl(PCI_CONFIG_DATA) >> ((offset & 2) * 8));
}

uint32_t pci_read_config_dword(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset)
{
    uint32_t addr = pci_make_addr(bus, dev, func, offset);
    outl(PCI_CONFIG_ADDR, addr);
    return inl(PCI_CONFIG_DATA);
}

void pci_write_config_byte(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset, uint8_t val)
{
    uint32_t addr = pci_make_addr(bus, dev, func, offset);
    outl(PCI_CONFIG_ADDR, addr);
    uint32_t data = inl(PCI_CONFIG_DATA);
    data &= ~(0xFFu << ((offset & 3) * 8));
    data |= ((uint32_t)val << ((offset & 3) * 8));
    outl(PCI_CONFIG_ADDR, addr);
    outl(PCI_CONFIG_DATA, data);
}

void pci_write_config_word(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset, uint16_t val)
{
    uint32_t addr = pci_make_addr(bus, dev, func, offset);
    outl(PCI_CONFIG_ADDR, addr);
    uint32_t data = inl(PCI_CONFIG_DATA);
    data &= ~(0xFFFFu << ((offset & 2) * 8));
    data |= ((uint32_t)val << ((offset & 2) * 8));
    outl(PCI_CONFIG_ADDR, addr);
    outl(PCI_CONFIG_DATA, data);
}

void pci_write_config_dword(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset, uint32_t val)
{
    uint32_t addr = pci_make_addr(bus, dev, func, offset);
    outl(PCI_CONFIG_ADDR, addr);
    outl(PCI_CONFIG_DATA, val);
}

static void pci_probe_device(uint8_t bus, uint8_t dev, uint8_t func)
{
    uint16_t vendor_id = pci_read_config_word(bus, dev, func, PCI_VENDOR_ID);
    if (vendor_id == 0xFFFF) {
        return;
    }

    struct pci_device *pdev = kmalloc(sizeof(*pdev));
    if (!pdev) {
        return;
    }
    memset(pdev, 0, sizeof(*pdev));

    pdev->bus = bus;
    pdev->dev = dev;
    pdev->func = func;
    pdev->vendor_id = vendor_id;
    pdev->device_id = pci_read_config_word(bus, dev, func, PCI_DEVICE_ID);
    pdev->revision = pci_read_config_byte(bus, dev, func, PCI_REVISION_ID);
    pdev->prog_if = pci_read_config_byte(bus, dev, func, PCI_PROG_IF);
    pdev->subclass = pci_read_config_byte(bus, dev, func, PCI_SUBCLASS);
    pdev->class_code = pci_read_config_byte(bus, dev, func, PCI_CLASS);
    pdev->header_type = pci_read_config_byte(bus, dev, func, PCI_HEADER_TYPE);
    pdev->irq_line = pci_read_config_byte(bus, dev, func, PCI_INT_LINE);
    pdev->irq_pin = pci_read_config_byte(bus, dev, func, PCI_INT_PIN);

    for (int i = 0; i < 6; i++) {
        pdev->bar[i] = pci_read_config_dword(bus, dev, func, PCI_BAR0 + i * 4);
    }

    pdev->next = g_pci_devices;
    g_pci_devices = pdev;
    g_pci_device_count++;

    const char *class_name = "Unknown";
    switch (pdev->class_code) {
        case PCI_CLASS_MASS_STORAGE: class_name = "Mass Storage"; break;
        case PCI_CLASS_NETWORK:      class_name = "Network"; break;
        case PCI_CLASS_DISPLAY:      class_name = "Display"; break;
        case PCI_CLASS_MULTIMEDIA:   class_name = "Multimedia"; break;
        case PCI_CLASS_MEMORY:       class_name = "Memory"; break;
        case PCI_CLASS_BRIDGE:       class_name = "Bridge"; break;
        case PCI_CLASS_COMMUNICATION: class_name = "Communication"; break;
        case PCI_CLASS_SYSTEM:       class_name = "System"; break;
        case PCI_CLASS_INPUT:        class_name = "Input"; break;
        case PCI_CLASS_SERIAL:       class_name = "Serial"; break;
    }

    dbg_debug("pci", "found device");
    dbg_debug_kv("pci", "bus", bus);
    dbg_debug_kv("pci", "dev", dev);
    dbg_debug_kv("pci", "func", func);
    dbg_debug_kv("pci", "vendor", pdev->vendor_id);
    dbg_debug_kv("pci", "device", pdev->device_id);
    dbg_debug_kv("pci", "class", pdev->class_code);
    (void)class_name;
}

void pci_init(void)
{
    /* Idempotent: ahci_init() and the usb drivers may all call this.
     * Requires the kernel heap, so call it after memory_init(). */
    if (g_pci_initialized) {
        return;
    }
    g_pci_devices = NULL;
    g_pci_device_count = 0;

    for (uint16_t bus = 0; bus < 256; bus++) {
        for (uint8_t dev = 0; dev < 32; dev++) {
            uint8_t funcs = 1;
            if (pci_read_config_byte(bus, dev, 0, PCI_HEADER_TYPE) & 0x80) {
                funcs = 8;
            }
            for (uint8_t func = 0; func < funcs; func++) {
                pci_probe_device(bus, dev, func);
            }
        }
    }
    dbg_info("pci", "enumeration complete");
    dbg_info_kv("pci", "device_count", g_pci_device_count);
    g_pci_initialized = true;
}

struct pci_device *pci_find_device(uint16_t vendor_id, uint16_t device_id)
{
    struct pci_device *dev = g_pci_devices;
    while (dev) {
        if (dev->vendor_id == vendor_id && dev->device_id == device_id) {
            return dev;
        }
        dev = dev->next;
    }
    return NULL;
}

struct pci_device *pci_find_class(uint8_t class_code, uint8_t subclass)
{
    struct pci_device *dev = g_pci_devices;
    while (dev) {
        if (dev->class_code == class_code && dev->subclass == subclass) {
            return dev;
        }
        dev = dev->next;
    }
    return NULL;
}

struct pci_device *pci_find_class_progif(uint8_t class_code, uint8_t subclass,
                                         uint8_t prog_if)
{
    struct pci_device *dev = g_pci_devices;
    while (dev) {
        if (dev->class_code == class_code && dev->subclass == subclass &&
            dev->prog_if == prog_if) {
            return dev;
        }
        dev = dev->next;
    }
    return NULL;
}

void pci_enable_device(struct pci_device *dev)
{
    if (!dev) {
        return;
    }
    uint16_t cmd = pci_read_config_word(dev->bus, dev->dev, dev->func, PCI_COMMAND);
    cmd |= PCI_COMMAND_IO | PCI_COMMAND_MEM | PCI_COMMAND_BUS;
    pci_write_config_word(dev->bus, dev->dev, dev->func, PCI_COMMAND, cmd);
}

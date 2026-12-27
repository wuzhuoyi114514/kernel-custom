#ifndef AKA_DRM_LINUX_H
#define AKA_DRM_LINUX_H
#include "../../include/aka_pci.h"
#include <stddef.h>
#include <sys/ioctl.h>
#include <drm.h>

/* Source-level subset for the user-mode PCI and DRM drivers. */
struct pci_dev {
    int fd;
    struct aka_pci_info info;
};
int pci_get_device(struct pci_dev *, uint16_t vendor, uint16_t device);
void *pci_iomap(struct pci_dev *, unsigned bar, unsigned long maxlen);
static inline uint16_t readw(const volatile void *addr) { return *(const volatile uint16_t *)addr; }
static inline uint32_t readl(const volatile void *addr) { return *(const volatile uint32_t *)addr; }
static inline void writel(uint32_t v, volatile void *addr) { *(volatile uint32_t *)addr = v; }

struct irq {
    int fd;
    int (*handler)(int, void *);
    void *data;
};
int request_irq(struct pci_dev *, struct irq *, int (*handler)(int, void *), void *);
int dispatch_irq(struct irq *, int timeout_ms);
void free_irq(struct pci_dev *, struct irq *);

struct drm_device {
    uint32_t width, height, pitch;
    volatile uint32_t *scanout;
    void (*flush)(struct drm_device *, const uint32_t *);
};
int bochs_probe(struct pci_dev *, struct drm_device *);
#endif

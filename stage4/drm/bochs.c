/* QEMU Standard VGA. Preserve the firmware's active DISPI mode and stride. */
#include "linux.h"
#include <errno.h>

static void bochs_flush(struct drm_device *dev, const uint32_t *pixels) {
    for (unsigned y = 0; y < dev->height; y++) {
        volatile uint32_t *row = dev->scanout + y * (dev->pitch / 4);
        for (unsigned x = 0; x < dev->width; x++) writel(*pixels++, row + x);
    }
}
int bochs_probe(struct pci_dev *pci, struct drm_device *dev) {
    int rc = pci_get_device(pci, 0x1234, 0x1111);
    if (rc) return rc;
    const uint8_t *regs = pci_iomap(pci, 2, 0);
    if (!regs) return -errno;
    const volatile uint16_t *dispi = (const volatile uint16_t *)(regs + 0x500);
    unsigned w = readw(dispi + 1), h = readw(dispi + 2), pitch = readw(dispi + 6) * 4;
    if (!w || !h || readw(dispi + 3) != 32 || !(readw(dispi + 4) & 1) ||
        readw(dispi + 8) || readw(dispi + 9) || pitch < 4 * w ||
        (uint64_t)h * pitch > pci->info.length[0]) return -ENODEV;
    void *fb = pci_iomap(pci, 0, h * pitch);
    if (!fb) return -errno;
    *dev = (struct drm_device){w, h, pitch, fb, bochs_flush};
    return 0;
}

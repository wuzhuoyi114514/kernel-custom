#include "linux.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <unistd.h>

int pci_get_device(struct pci_dev *pdev, uint16_t vendor, uint16_t device) {
    int fd = open(AKA_PCI_NODE, O_RDWR | O_CLOEXEC);
    if (fd < 0) return -errno;
    struct aka_pci_info info = {0};
    while (!ioctl(fd, AKA_PCI_ENUM, &info)) {
        if (info.vendor == vendor && info.device == device) {
            if (ioctl(fd, AKA_PCI_CLAIM, info.index)) break;
            *pdev = (struct pci_dev){fd, info};
            return 0;
        }
        info.index++;
    }
    int err = errno;
    close(fd);
    return -err;
}
void *pci_iomap(struct pci_dev *dev, unsigned bar, unsigned long maxlen) {
    if (bar >= 6 || !dev->info.length[bar]) return NULL;
    size_t n = dev->info.length[bar];
    if (maxlen && maxlen < n) n = maxlen;
    int prot = PROT_READ | (dev->info.writable & (1u << bar) ? PROT_WRITE : 0);
    void *ptr = mmap(NULL, n, prot, MAP_SHARED, dev->fd, AKA_PCI_OFFSET(bar));
    return ptr == MAP_FAILED ? NULL : ptr;
}
int request_irq(struct pci_dev *dev, struct irq *irq, int (*handler)(int, void *), void *data) {
    int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd < 0) return -errno;
    if (ioctl(dev->fd, AKA_PCI_IRQ, fd)) {
        int err = errno;
        close(fd);
        return -err;
    }
    *irq = (struct irq){fd, handler, data};
    return 0;
}
int dispatch_irq(struct irq *irq, int timeout_ms) {
    struct pollfd p = {.fd = irq->fd, .events = POLLIN};
    int n = poll(&p, 1, timeout_ms);
    if (n <= 0) return n ? -errno : -ETIMEDOUT;
    uint64_t count;
    if (read(irq->fd, &count, sizeof(count)) != sizeof(count)) return -EIO;
    /* Coalesced notifications. The handler drains the device status. */
    return irq->handler(0, irq->data);
}
void free_irq(struct pci_dev *dev, struct irq *irq) {
    ioctl(dev->fd, AKA_PCI_IRQ, -1);
    close(irq->fd);
}

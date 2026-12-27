#ifndef AKA_PCI_H
#define AKA_PCI_H
#include <stdint.h>

/* Stage4 Linux ABI. Enumerate exportable functions, claim one per open file.
 * mmap offset selects a BAR, never a physical address. Only root can open,
 * acquire resources or map. Control fds and mappings are process-local
 * (no fork, exec or SCM_RIGHTS). Both retain the lease until released. */
#define AKA_PCI_NODE "/dev/aka-pci"
#define AKA_PCI_ENUM  0x4101u /* in/out struct aka_pci_info, zero-based index */
#define AKA_PCI_CLAIM 0x4102u /* index */
#define AKA_PCI_IRQ   0x4103u /* empty non-semaphore eventfd, or -1 to detach */
/* Only for QEMU EDU. Raw writes to its DMA-capable BAR are forbidden. */
#define AKA_PCI_EDU_RAISE 0x4104u
/* Read eventfd once, then drain STATUS (0x24). MSI stays masked until all
 * causes are cleared. Partial ACK re-notifies. The bound owner may ACK
 * after dropping root. Repeated causes coalesce, eventfd is not an IRQ total. */
#define AKA_PCI_EDU_ACK   0x4105u
#define AKA_PCI_OFFSET(bar) ((uint64_t)(bar) << 32)
struct aka_pci_info {
    uint32_t index;
    uint16_t vendor, device;
    uint8_t bus, slot, function, class_code;
    uint32_t writable; /* bit per BAR */
    uint64_t length[6];
};
#endif

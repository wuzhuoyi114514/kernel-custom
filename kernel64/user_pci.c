/* Only boot-validated, unowned PCI windows can be leased to a driver.
 * No raw configuration writes, physical addresses or DMA API. */
#include "files.h"
#include <aka_pci.h>
#include <pci.h>
#include <fb.h>
#include <fbcon.h>

struct pci_export {
    struct pci_device *dev;
    struct aka_pci_info info;
    uintptr_t base[6];
    struct file *owner;
    unsigned msi;
};
static struct pci_export devices[2];
static unsigned count;
/* Only EDU exports MSI. INTx stays disabled, including while MSI is masked. */
static struct file *irq_event;
static struct pci_export *irq_source;
static bool irq_pending;

#define EDU_STATUS 0x24
#define EDU_RAISE  0x60
#define EDU_ACK    0x64
static volatile uint32_t *edu_reg(struct pci_export *e, unsigned offset) {
    return (volatile uint32_t *)(e->base[0] + offset);
}

#define CONFIG(d) (d)->bus, (d)->dev, (d)->func
static unsigned msi_cap(struct pci_device *d) {
    unsigned at = pci_read_config_byte(CONFIG(d), PCI_CAP_PTR);
    for (unsigned i = 0; i < 48 && at >= 64 && at <= 240 && !(at & 3); i++) {
        unsigned cap = pci_read_config_dword(CONFIG(d), at);
        if ((cap & 255) == 5) return at;
        at = (cap >> 8) & 255;
    }
    return 0;
}
static bool window(const struct multiboot_info *mb, struct pci_export *e, unsigned bar,
                   size_t size, bool writable) {
    uint32_t raw = e->dev->bar[bar];
    /* The two supported QEMU devices have 32-bit memory BARs. */
    uintptr_t base = raw & ~15u;
    if ((raw & 7) || base < LOW_END || base % PAGE || base + size > (1UL << 32)) return false;
    /* memory_start has already validated the boot map. Never export RAM. */
    uintptr_t end = (uintptr_t)mb->mmap_addr + mb->mmap_length;
    for (uintptr_t p = mb->mmap_addr; p + sizeof(struct multiboot_mmap_entry) <= end;) {
        const struct multiboot_mmap_entry *m = (void *)p;
        p += 4 + m->size;
        if (m->type != 1 || m->addr_high || m->addr_low >= base + size) continue;
        if (m->len_high || (uintptr_t)m->addr_low + m->len_low > base) return false;
    }
    if (!paging_map_mmio64(base, size)) return false;
    e->base[bar] = base;
    e->info.length[bar] = size;
    if (writable) e->info.writable |= 1u << bar;
    return true;
}
void user_pci_init(const struct multiboot_info *mb) {
    pci_init();
    struct pci_device *vga = pci_find_device(0x1234, 0x1111);
    struct pci_device *edu = pci_find_device(0x1234, 0x11e8);
    if (vga && g_fb_ready && (pci_read_config_word(CONFIG(vga), PCI_COMMAND) & PCI_COMMAND_MEM) &&
        (uintptr_t)fb_get_base() == (vga->bar[0] & ~15u) &&
        fb_native_color(0xff) == 0xff) {
        struct pci_export e = {.dev = vga};
        size_t bytes = (size_t)fb_get_pitch() * fb_get_height();
        if (bytes && bytes <= 16 * 1024 * 1024 && window(mb, &e, 2, PAGE, false) &&
            window(mb, &e, 0, UP(bytes), true)) devices[count++] = e;
    }
    if (edu) {
        /* EDU's DMA registers share the IRQ page. Never map it writable. */
        struct pci_export e = {.dev = edu, .msi = msi_cap(edu)};
        if (e.msi && window(mb, &e, 0, PAGE, false)) {
            unsigned cmd = pci_read_config_word(CONFIG(edu), PCI_COMMAND);
            pci_write_config_dword(CONFIG(edu), PCI_COMMAND,
                                   (cmd | PCI_COMMAND_MEM | PCI_COMMAND_INT) & ~PCI_COMMAND_BUS);
            devices[count++] = e;
        }
    }
    for (unsigned i = 0; i < count; i++) {
        struct pci_device *d = devices[i].dev;
        struct aka_pci_info *info = &devices[i].info;
        info->index = i;
        info->vendor = d->vendor_id;
        info->device = d->device_id;
        info->bus = d->bus;
        info->slot = d->dev;
        info->function = d->func;
        info->class_code = d->class_code;
    }
}
static void enable_msi(struct pci_export *e, bool enabled) {
    struct pci_device *d = e->dev;
    uint32_t cap = pci_read_config_dword(CONFIG(d), e->msi) & ~(0x71u << 16);
    pci_write_config_dword(CONFIG(d), e->msi, cap | ((uint32_t)enabled << 16));
}
static void route_msi(struct pci_export *e, struct file *event) {
    struct pci_device *d = e->dev;
    unsigned at = e->msi;
    enable_msi(e, false);
    /* PCI MSI is a bus-master write. Disable it again on detach. */
    unsigned cmd = pci_read_config_word(CONFIG(d), PCI_COMMAND);
    pci_write_config_dword(CONFIG(d), PCI_COMMAND,
                           event ? cmd | PCI_COMMAND_BUS : cmd & ~PCI_COMMAND_BUS);
    *edu_reg(e, EDU_ACK) = UINT32_MAX;
    irq_pending = false;
    irq_source = event ? e : NULL;
    drop(irq_event);
    irq_event = event;
    if (!event) return;
    event->refs++;
    pci_write_config_dword(CONFIG(d), at + 4, 0xfee00000u | (cpus[0].apic << 12));
    bool wide = pci_read_config_dword(CONFIG(d), at) & (1u << 23);
    if (wide) pci_write_config_dword(CONFIG(d), at + 8, 0);
    pci_write_config_word(CONFIG(d), at + (wide ? 12 : 8), USER_MSI);
    enable_msi(e, true);
}
/* One notification per outstanding batch. A full eventfd is already readable.
 * EDU keeps the cause bits latched even with MSI and INTx delivery disabled. */
static void notify_irq(void) {
    irq_pending = true;
    if (irq_event->counter == UINT64_MAX - 1) return;
    irq_event->counter++;
    if (irq_event->counter == 1) file_changed(irq_event);
}
void user_pci_interrupt(void) {
    /* Ignore stale LAPIC deliveries after teardown or a new claim. */
    if (!irq_source || irq_pending || !*edu_reg(irq_source, EDU_STATUS)) return;
    enable_msi(irq_source, false);
    notify_irq();
}
void user_pci_close(struct file *f) {
    if (!f->device) return;
    if (f->device->msi && irq_event) route_msi(f->device, NULL);
    f->device->owner = NULL;
}
long user_pci_ioctl(struct process *p, struct file *f, unsigned cmd, uintptr_t arg) {
    /* A bound driver may still acknowledge its own latched status after
     * dropping privilege. No new mapping, device or interrupt can be acquired. */
    if (cmd == AKA_PCI_EDU_ACK && f->device && f->device == irq_source) {
        if (!irq_pending || !(*edu_reg(irq_source, EDU_STATUS) & (uint32_t)arg)) return -EINVAL;
        *edu_reg(irq_source, EDU_ACK) = arg;
        if (*edu_reg(irq_source, EDU_STATUS)) notify_irq();
        else {
            irq_pending = false;
            enable_msi(irq_source, true);
        }
        return 0;
    }
    if (p->uid) return -EACCES;
    switch (cmd) {
    case AKA_PCI_ENUM: {
        if (!user_range(p->mm, arg, sizeof(struct aka_pci_info), true)) return -EFAULT;
        unsigned i = ((struct aka_pci_info *)arg)->index;
        if (i >= count) return -ENODEV;
        memcpy((void *)arg, &devices[i].info, sizeof(struct aka_pci_info));
        return 0;
    }
    case AKA_PCI_CLAIM:
        if (arg >= count) return -ENODEV;
        if (f->device || devices[arg].owner) return -EBUSY;
        f->device = &devices[arg];
        f->device->owner = f;
        return 0;
    case AKA_PCI_IRQ:
        if (!f->device || !f->device->msi) return -EOPNOTSUPP;
        if ((int)arg == -1) {
            route_msi(f->device, NULL);
            return 0;
        }
        if (arg >= MAX_FD || !p->files[arg] || p->files[arg]->kind != EVENTFD) return -EBADF;
        if (irq_event) return -EBUSY;
        if (p->files[arg]->semaphore || p->files[arg]->counter) return -EINVAL;
        route_msi(f->device, p->files[arg]);
        return 0;
    case AKA_PCI_EDU_RAISE:
        if (!f->device || f->device != irq_source) return -EOPNOTSUPP;
        *edu_reg(irq_source, EDU_RAISE) = arg;
        return 0;
    default: return -ENOTTY;
    }
}
long user_pci_window(struct file *f, uint64_t offset, size_t length, bool write) {
    struct pci_export *e = f->device;
    unsigned bar = offset >> 32;
    if (!e) return -EACCES;
    if (bar >= 6 || (uint32_t)offset || length > e->info.length[bar]) return -EINVAL;
    if (write && !(e->info.writable & (1u << bar))) return -EACCES;
    if (write && e->base[bar] == (uintptr_t)fb_get_base()) fbcon_invalidate();
    return e->base[bar];
}

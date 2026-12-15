#include <stdint.h>
#include <stddef.h>
#include "string.h"
#include "ahci.h"
#include "pci.h"
#include "memory.h"
#include "debug.h"
#include "pit.h"

static struct ahci_hba_port g_ahci_ports[AHCI_MAX_PORTS];
static uint8_t g_ahci_num_ports;
static volatile struct ahci_hba_mem *g_hba;

_Static_assert(sizeof(struct ahci_port_regs) == 0x80, "AHCI port register size");
_Static_assert(offsetof(struct ahci_hba_mem, ports) == 0x100, "AHCI port register offset");

static void *ahci_alloc_page(void)
{
    return pmm_alloc_page();
}

static int ahci_port_cmd_stop(volatile struct ahci_port_regs *port)
{
    port->cmd &= ~AHCI_PORT_CMD_ST;
    for (uint32_t i = 0; port->cmd & AHCI_PORT_CMD_CR; i++) {
        if (i >= 500 || !pit_delay_ms(1)) return -1;
    }
    /* FRE may only be cleared after the command engine has stopped. */
    port->cmd &= ~AHCI_PORT_CMD_FRE;
    for (uint32_t i = 0; port->cmd & AHCI_PORT_CMD_FR; i++) {
        if (i >= 500 || !pit_delay_ms(1)) return -1;
    }
    return 0;
}

static void ahci_port_init(struct ahci_hba_port *port, uint32_t port_num)
{
    port->port_num = port_num;
    port->present = false;
    port->atapi = false;

    port->regs = &g_hba->ports[port_num];
    volatile struct ahci_port_regs *regs = port->regs;

    regs->ie = 0;
    if (ahci_port_cmd_stop(regs) != 0) return;

    /* Power up/staggered spin-up, then assert DET=1 for at least 1 ms
     * and RELEASE it to DET=0. Leaving DET=1 holds real SATA disks reset. */
    regs->cmd |= AHCI_PORT_CMD_POD | AHCI_PORT_CMD_SPIN;
    if (!(regs->ssts & 0xFu)) {
        if (!pit_delay_ms(10) || !(regs->ssts & 0xFu)) return;
    }
    regs->serr = 0xFFFFFFFF;
    regs->is = 0xFFFFFFFF;

    port->cmd_list = ahci_alloc_page();
    if (!port->cmd_list) {
        return;
    }
    memset(port->cmd_list, 0, 0x1000);
    regs->cmd_list_lo = (uint32_t)(uintptr_t)port->cmd_list;
    regs->cmd_list_hi = 0;

    port->fis = ahci_alloc_page();
    if (!port->fis) {
        return;
    }
    memset(port->fis, 0, 0x1000);
    regs->fis_lo = (uint32_t)(uintptr_t)port->fis;
    regs->fis_hi = 0;

    for (int i = 0; i < AHCI_MAX_CMD_SLOTS; i++) {
        port->cmd_tables[i] = ahci_alloc_page();
        if (!port->cmd_tables[i]) {
            return;
        }
        memset(port->cmd_tables[i], 0, 0x1000);
        struct ahci_cmd_header *hdr = (struct ahci_cmd_header *)(port->cmd_list + i * 0x20);
        hdr->prdtl = AHCI_MAX_PRDT_ENTRIES;
        hdr->ctba_lo = (uint32_t)(uintptr_t)port->cmd_tables[i];
        hdr->ctba_hi = 0;
    }

    regs->cmd = regs->cmd | AHCI_PORT_CMD_FRE;

    /* Receive reset FISes into our buffer while the command engine stays
     * stopped. Releasing reset before FRE could lose the disk signature. */
    uint32_t sctl = regs->sctl & ~0xF0Fu;
    regs->sctl = sctl | 0x301u;
    bool reset_delay = pit_delay_ms(2);
    regs->sctl = sctl | 0x300u;
    if (!reset_delay) return;
    for (uint32_t i = 0; i < 1000; i++) {
        if ((regs->ssts & 0xF0Fu) == 0x103u) break;
        if (!pit_delay_ms(1)) return;
    }
    if ((regs->ssts & 0xF0Fu) != 0x103u) return;
    regs->serr = 0xFFFFFFFF;

    /* FIS reception must run for the reset signature/taskfile to update. */
    for (uint32_t i = 0; regs->tfd & 0x88u; i++) {
        if (i >= 5000 || !pit_delay_ms(1)) return;
    }
    uint32_t sig = regs->sig;
    if (sig == AHCI_SIG_ATAPI) port->atapi = true;
    if (sig != AHCI_SIG_ATA) return;
    regs->cmd = regs->cmd | AHCI_PORT_CMD_ST;

    regs->ie = 0;
    port->present = true;
}

bool ahci_init(void)
{
    g_ahci_num_ports = 0;
    g_hba = NULL;

    /* pci_init() is idempotent and may have already been called; it
     * requires kmalloc, so it must run after memory_init(). */
    pci_init();

    struct pci_device *ahci = pci_find_class_progif(PCI_CLASS_MASS_STORAGE, 0x06, 0x01);
    if (!ahci) {
        return false;
    }

    pci_enable_device(ahci);

    uint32_t bar4 = ahci->bar[5];
    if ((bar4 & 7u) != 0) return false;
    uint64_t base;
    base = bar4 & 0xFFFFFFF0u;
    if (base == 0 || base >= 0x100000000ULL) {
        dbg_msg("ahci", "HBA MMIO above 4GB, unsupported");
        return false;
    }
    g_hba = (volatile struct ahci_hba_mem *)(uintptr_t)base;
#ifdef AG_NATIVE64
    if (!paging_map_mmio64(base, 0x2000)) return false;
#else
    for (uint32_t offset = 0; offset < 0x2000; offset += 0x1000) {
        uint32_t address = ((uint32_t)base & ~0xFFFu) + offset;
        page_map(kernel_pd, address, address, PAGE_WRITE | PAGE_PCD | PAGE_PWT);
    }
    paging_switch_directory(kernel_pd);
#endif

    /* Firmware may continue servicing the controller in SMM until OS
     * ownership is requested. Do not touch its DMA engines before handoff. */
    if (g_hba->vs >= 0x00010200u && (g_hba->cap2 & 1u)) {
        g_hba->bohc |= 1u << 1;
        for (uint32_t i = 0; g_hba->bohc & ((1u << 0) | (1u << 4)); i++) {
            if (i >= 2500 || !pit_delay_ms(1)) {
                dbg_msg("ahci", "firmware ownership handoff timed out");
                return false;
            }
        }
    }

    uint32_t cap = g_hba->cap;
    uint32_t num_ports = (cap & 0x1F) + 1;
    if (num_ports > AHCI_MAX_PORTS) {
        num_ports = AHCI_MAX_PORTS;
    }

    if (!(g_hba->ghc & AHCI_GHC_AE)) {
        g_hba->ghc = AHCI_GHC_AE;
        if (!(g_hba->ghc & AHCI_GHC_AE)) return false;
    }

    /* This driver is pure polling (CI register). Keep interrupt
     * generation off so a completion FIS cannot assert the device IRQ
     * line after ExitBootServices with no ISR registered. */
    g_hba->ghc &= ~(uint32_t)AHCI_GHC_IE;

    for (uint32_t i = 0; i < num_ports; i++) {
        if (g_hba->pi & (1u << i)) {
            ahci_port_init(&g_ahci_ports[g_ahci_num_ports], i);
            if (g_ahci_ports[g_ahci_num_ports].present) {
                g_ahci_num_ports++;
            }
        }
    }

    return g_ahci_num_ports > 0;
}

static struct ahci_hba_port *ahci_find_port(uint8_t port)
{
    for (uint8_t i = 0; i < g_ahci_num_ports; i++) {
        if (g_ahci_ports[i].port_num == port && g_ahci_ports[i].present) {
            return &g_ahci_ports[i];
        }
    }
    return NULL;
}

static void ahci_build_cmd(struct ahci_hba_port *port, uint8_t slot, uint32_t lba, uint8_t count, const uint8_t *buf, bool write)
{
    struct ahci_cmd_tbl *cmd_tbl = (struct ahci_cmd_tbl *)port->cmd_tables[slot];
    struct ahci_cmd_header *hdr = (struct ahci_cmd_header *)(port->cmd_list + slot * 0x20);

    memset(cmd_tbl, 0, 0x1000);

    uint8_t *cfis = cmd_tbl->cfis;
    cfis[0] = 0x27;
    cfis[1] = 0x80;
    cfis[2] = write ? 0x35 : 0x25;
    cfis[4] = (uint8_t)(lba & 0xFF);
    cfis[5] = (uint8_t)((lba >> 8) & 0xFF);
    cfis[6] = (uint8_t)((lba >> 16) & 0xFF);
    cfis[7] = 0x40;
    cfis[8] = (uint8_t)((lba >> 24) & 0xFF);
    cfis[9] = 0x00;
    cfis[10] = 0x00;
    cfis[11] = 0x00;
    cfis[12] = count;
    cfis[13] = 0x00;
    cfis[14] = 0x00;

    uint32_t bytes = count * AHCI_SECTOR_SIZE;
    uint32_t pages = (bytes + 0xFFF) / 0x1000;
    if (pages > AHCI_MAX_PRDT_ENTRIES) {
        pages = AHCI_MAX_PRDT_ENTRIES;
    }

    for (uint32_t i = 0; i < pages; i++) {
        uint32_t offset = i * 0x1000;
        uint32_t chunk = bytes - offset;
        if (chunk > 0x1000) chunk = 0x1000;

        cmd_tbl->prdt[i].dba_lo = (uint32_t)(uintptr_t)(buf + offset);
        cmd_tbl->prdt[i].dba_hi = 0;
        cmd_tbl->prdt[i].dbc_i = (chunk - 1) | (0u << 31);
    }

    hdr->prdbc = 0;
    hdr->flags = 5u | (write ? (1u << 6) : 0u);
    hdr->prdtl = pages;
}

static int ahci_issue_cmd(struct ahci_hba_port *port, uint8_t slot)
{
    volatile struct ahci_port_regs *regs = port->regs;

    for (uint32_t i = 0; regs->tfd & 0x88u; i++) {
        if (i >= 5000 || !pit_delay_ms(1)) return -1;
    }
    regs->is = 0xFFFFFFFF;
    __asm__ volatile ("" ::: "memory");
    regs->ci = (1u << slot);

    for (uint32_t i = 0; i < 5000; i++) {
        /* Allow fast completions to retire without programming the PIT. */
        for (uint32_t poll = 0; poll < 1000; poll++) {
            if (regs->is & 0x7D800000u) return -1;
            if (!(regs->ci & (1u << slot))) {
                __asm__ volatile ("" ::: "memory");
                return (regs->tfd & 0x21u) ? -1 : 0;
            }
            __asm__ volatile ("pause" ::: "memory");
        }
        if (!pit_delay_ms(1)) return -1;
    }

    return -1;
}

int ahci_read_sectors(uint8_t port, uint32_t lba, uint8_t *buffer, uint32_t count)
{
    struct ahci_hba_port *p = ahci_find_port(port);
    if (!p) {
        return -1;
    }

    uint8_t slot = 0;
    for (slot = 0; slot < AHCI_MAX_CMD_SLOTS; slot++) {
        if (!(p->regs->sact & (1u << slot)) && !(p->regs->ci & (1u << slot))) {
            break;
        }
    }
    if (slot >= AHCI_MAX_CMD_SLOTS) {
        return -1;
    }

    uint32_t pages = (count * AHCI_SECTOR_SIZE + 0xFFF) / 0x1000;
    for (uint32_t p_idx = 0; p_idx < pages; p_idx++) {
        uint32_t offset = p_idx * 0x1000;
        uint32_t chunk = count * AHCI_SECTOR_SIZE - offset;
        if (chunk > 0x1000) chunk = 0x1000;
        ahci_build_cmd(p, slot, lba + (offset / AHCI_SECTOR_SIZE), chunk / AHCI_SECTOR_SIZE, buffer + offset, false);
        if (ahci_issue_cmd(p, slot) != 0) {
            return -1;
        }
    }

    return 0;
}

int ahci_write_sectors(uint8_t port, uint32_t lba, const uint8_t *buffer, uint32_t count)
{
    struct ahci_hba_port *p = ahci_find_port(port);
    if (!p) {
        return -1;
    }

    uint8_t slot = 0;
    for (slot = 0; slot < AHCI_MAX_CMD_SLOTS; slot++) {
        if (!(p->regs->sact & (1u << slot)) && !(p->regs->ci & (1u << slot))) {
            break;
        }
    }
    if (slot >= AHCI_MAX_CMD_SLOTS) {
        return -1;
    }

    uint32_t pages = (count * AHCI_SECTOR_SIZE + 0xFFF) / 0x1000;
    for (uint32_t p_idx = 0; p_idx < pages; p_idx++) {
        uint32_t offset = p_idx * 0x1000;
        uint32_t chunk = count * AHCI_SECTOR_SIZE - offset;
        if (chunk > 0x1000) chunk = 0x1000;
        ahci_build_cmd(p, slot, lba + (offset / AHCI_SECTOR_SIZE), chunk / AHCI_SECTOR_SIZE, buffer + offset, true);
        if (ahci_issue_cmd(p, slot) != 0) {
            return -1;
        }
    }

    return 0;
}

/* All sector I/O is synchronous. FLUSH CACHE is a non-data command and
 * must not reuse a slot still owned by the controller after an I/O timeout. */
int ahci_flush_cache(uint8_t port_num)
{
    struct ahci_hba_port *port = ahci_find_port(port_num);
    if (!port || port->regs->ci || port->regs->sact) return -1;
    struct ahci_cmd_header *header = (void *)port->cmd_list;
    struct ahci_cmd_tbl *table = (void *)port->cmd_tables[0];
    memset(table->cfis, 0, sizeof(table->cfis));
    table->cfis[0] = 0x27; /* Register FIS, host to device */
    table->cfis[1] = 0x80;
    table->cfis[2] = 0xE7; /* FLUSH CACHE */
    header->flags = 5;
    header->prdtl = 0;
    header->prdbc = 0;
    return ahci_issue_cmd(port, 0);
}

uint8_t ahci_num_present_ports(void)
{
    return g_ahci_num_ports;
}

/* HBA port number of the `index`-th port that has an attached device.
 * Returns 0xFF when index >= ahci_num_present_ports(). */
uint8_t ahci_present_port(uint8_t index)
{
    if (index >= g_ahci_num_ports) {
        return 0xFF;
    }
    return g_ahci_ports[index].port_num;
}

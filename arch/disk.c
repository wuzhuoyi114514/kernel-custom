#include <stdint.h>
#include "../include/debug.h"
#include "../include/io.h"
#include "../include/ahci.h"
#include "../include/disk.h"
#include "../include/memory.h"
#include "pit.h"

static uint8_t *g_boot_disk;
static uint32_t g_boot_disk_sectors;

bool disk_boot_module_init(uint32_t mb_magic, uint32_t mb_info_addr)
{
    g_boot_disk = 0;
    g_boot_disk_sectors = 0;
    if (mb_magic != 0x2BADB002u || !mb_info_addr ||
        mb_info_addr > 128u * 1024u * 1024u - sizeof(struct multiboot_info)) {
        return false;
    }
    const struct multiboot_info *mb = (const void *)(uintptr_t)mb_info_addr;
    if (!(mb->flags & (1u << 3)) || !mb->mods_count || !mb->mods_addr ||
        mb->mods_addr > 128u * 1024u * 1024u - sizeof(struct multiboot_module)) {
        return false;
    }
    const struct multiboot_module *module = (const void *)(uintptr_t)mb->mods_addr;
    if (module->mod_start < USER_STACK_TOP || module->mod_end <= module->mod_start ||
        module->mod_end > 128u * 1024u * 1024u) {
        return false;
    }
    uint32_t bytes = module->mod_end - module->mod_start;
    if (bytes < 2048u || (bytes & 511u)) return false;
    uint8_t *image = (void *)(uintptr_t)module->mod_start;
    /* The first module is a raw ext2 filesystem, with its superblock at
     * byte 1024. Read bytes to avoid alignment assumptions. */
    if (image[1024u + 56u] != 0x53 || image[1024u + 57u] != 0xEF) return false;
#ifdef AG_NATIVE64
    /* Low physical pages may be shadowed by a fixed-address Linux ELF. */
    image += PHYSICAL_ALIAS;
#endif
    g_boot_disk = image;
    g_boot_disk_sectors = bytes / 512u;
    dbg_kv("disk", "boot module sectors", g_boot_disk_sectors);
    return true;
}

static bool boot_disk_range(uint32_t lba, uint32_t sector_count)
{
    return g_boot_disk && lba <= g_boot_disk_sectors &&
           sector_count <= g_boot_disk_sectors - lba;
}

/*
 * Disk backend selection.
 *
 * The legacy path below speaks PIO ATA on channel 0 (port 0x1F0). Modern
 * machines expose their SATA disks as AHCI controllers instead, so when
 * disk_ahci_init() succeeds the disk layer routes drives 0/1 to the first
 * two AHCI ports that have attached devices. Call disk_ahci_init() after
 * memory_init() (PCI enumeration kmallocs) and before
 * probe_ext2_partition().
 */
static int g_disk_ahci = 0;
static uint8_t g_ahci_drive_map[2] = {0, 0};
static uint8_t g_ahci_map_len = 0;

bool disk_ahci_init(void)
{
    if (!ahci_init()) {
        dbg_msg("disk", "no AHCI backend, keeping PIO");
        return false;
    }

    g_ahci_map_len = 0;
    for (uint8_t i = 0; i < 2 && i < ahci_num_present_ports(); i++) {
        g_ahci_drive_map[i] = ahci_present_port(i);
        g_ahci_map_len++;
    }
    g_disk_ahci = 1;
    dbg_kv("disk", "ahci backend, drives mapped", g_ahci_map_len);
    return true;
}

#define ATA_BASE 0x1F0
#define ATA_REG_DATA        (ATA_BASE + 0)
#define ATA_REG_SECCOUNT    (ATA_BASE + 2)
#define ATA_REG_LBA_LOW     (ATA_BASE + 3)
#define ATA_REG_LBA_MID     (ATA_BASE + 4)
#define ATA_REG_LBA_HIGH    (ATA_BASE + 5)
#define ATA_REG_DEVICE      (ATA_BASE + 6)
#define ATA_REG_COMMAND     (ATA_BASE + 7)
#define ATA_REG_STATUS      (ATA_BASE + 7)
#define ATA_SR_BSY  0x80
#define ATA_SR_DRQ  0x08
#define ATA_SR_ERR  0x01

extern void outb(uint16_t port, uint8_t val);
extern uint8_t inb(uint16_t port);
extern void insw(uint16_t port, void *addr, uint32_t count);
extern void outsw(uint16_t port, const void *addr, uint32_t count);

/* Probe whether an ATA device responds on the given drive (0 or 1).
 * Status reads of 0xFF indicate no device on the bus. */
bool disk_drive_present(uint32_t drive) {
#ifdef AG_NATIVE64
    if (drive == DISK_NVME) return nvme_init();
    if (drive == DISK_USB) return usb_disk_init();
#endif
    if (drive == DISK_BOOT_DRIVE) return g_boot_disk != 0;
    if (g_disk_ahci) {
        return drive < g_ahci_map_len;
    }
    if (drive >= 2) return false;
    uint8_t devsel = (drive == 0) ? 0xE0 : 0xF0;
    outb(ATA_REG_DEVICE, devsel);
    for (volatile int d = 0; d < 1000; d++);
    uint8_t status = inb(ATA_REG_STATUS);
    return status != 0 && status != 0xFF;
}

bool disk_read_ex(uint32_t drive, uint32_t lba, uint8_t *buffer, uint32_t sector_count) {
#ifdef AG_NATIVE64
    if (drive == DISK_NVME) return nvme_io(lba, buffer, sector_count, false);
    if (drive == DISK_USB) return usb_disk_io(lba, buffer, sector_count, false);
#endif
    if (drive == DISK_BOOT_DRIVE) {
        if (!boot_disk_range(lba, sector_count) || (!buffer && sector_count)) return false;
        if (sector_count) memcpy(buffer, g_boot_disk + lba * 512u, sector_count * 512u);
        return true;
    }
    if (drive >= 2 || (g_disk_ahci && drive >= g_ahci_map_len)) return false;
    if (g_disk_ahci && drive < g_ahci_map_len) {
        if (ahci_read_sectors(g_ahci_drive_map[drive], lba, buffer, sector_count) != 0) {
            dbg_msg("disk", "ahci read failed");
            return false;
        }
        return true;
    }
    int timeout = 1000000;
    while ((inb(ATA_REG_STATUS) & ATA_SR_BSY) && timeout--);
    if (timeout <= 0) {
        dbg_msg("disk", "read: BSY stuck, no device");
        return false;
    }

    uint8_t devsel = (drive == 0) ? 0xE0 : 0xF0;
    outb(ATA_REG_DEVICE, devsel | ((lba >> 24) & 0x0F));
    outb(ATA_REG_SECCOUNT, sector_count);
    outb(ATA_REG_LBA_LOW,  (uint8_t)(lba));
    outb(ATA_REG_LBA_MID,  (uint8_t)(lba >> 8));
    outb(ATA_REG_LBA_HIGH, (uint8_t)(lba >> 16));
    outb(ATA_REG_COMMAND, 0x20);

    for (volatile int d = 0; d < 1000; d++);

    for (uint32_t i = 0; i < sector_count; i++) {
        int error_count = 0;
        uint8_t status;

        while (error_count < 3) {
            int t = 1000000;
            uint8_t *sector_buffer = buffer + (i * 512);

            while (t--) {
                status = inb(0x3F6);

                if (status & ATA_SR_ERR) {
                    dbg_msg("disk", "ata read error (retry...)");
                    break;
                }

                if (!(status & ATA_SR_BSY) && (status & ATA_SR_DRQ))
                    break;
            }

            if (status & ATA_SR_ERR) {
                error_count++;
                for (volatile int k = 0; k < 10000; k++);
                continue;
            }
            if (t > 0) {
                insw(ATA_REG_DATA, sector_buffer, 256);
                break;
            }

            error_count++;
            for (volatile int k = 0; k < 10000; k++);
        }

        if (error_count >= 3) {
            dbg_msg("disk", "ata timeout after 3 retries");
            return false;
        }
    }
    return true;
}

/* Drive holding the root filesystem; selected by probe_ext2_partition(). */
uint32_t g_root_drive = 0;
static bool needs_flush[2];

bool disk_read(uint32_t lba, uint8_t *buffer, uint32_t sector_count) {
    return disk_read_ex(g_root_drive, lba, buffer, sector_count);
}

bool disk_write_ex(uint32_t drive, uint32_t lba, const uint8_t *buffer, uint32_t sector_count) {
#ifdef AG_NATIVE64
    if (drive == DISK_NVME) return nvme_io(lba, (void *)buffer, sector_count, true);
    if (drive == DISK_USB) return usb_disk_io(lba, (void *)buffer, sector_count, true);
#endif
    if (drive == DISK_BOOT_DRIVE) {
        if (!boot_disk_range(lba, sector_count) || (!buffer && sector_count)) return false;
        if (sector_count) memcpy(g_boot_disk + lba * 512u, buffer, sector_count * 512u);
        return true;
    }
    if (drive >= 2 || (g_disk_ahci && drive >= g_ahci_map_len)) return false;
    if (g_disk_ahci && drive < g_ahci_map_len) {
        if (ahci_write_sectors(g_ahci_drive_map[drive], lba, buffer, sector_count) != 0) {
            dbg_msg("disk", "ahci write failed");
            return false;
        }
        needs_flush[drive] = true;
        return true;
    }
    int timeout = 1000000;
    while ((inb(ATA_REG_STATUS) & ATA_SR_BSY) && timeout--);
    if (timeout <= 0) {
        dbg_msg("disk", "write: BSY stuck, no device");
        return false;
    }

    uint8_t devsel = (drive == 0) ? 0xE0 : 0xF0;
    outb(ATA_REG_DEVICE, devsel | ((lba >> 24) & 0x0F));
    outb(ATA_REG_SECCOUNT, sector_count);
    outb(ATA_REG_LBA_LOW,  (uint8_t)(lba));
    outb(ATA_REG_LBA_MID,  (uint8_t)(lba >> 8));
    outb(ATA_REG_LBA_HIGH, (uint8_t)(lba >> 16));
    outb(ATA_REG_COMMAND, 0x30);

    for (volatile int d = 0; d < 1000; d++);

    for (uint32_t i = 0; i < sector_count; i++) {
        int error_count = 0;
        uint8_t status;
        const uint8_t *sector_buffer = buffer + (i * 512);

        /* Wait for DRQ (the controller is ready to accept the data). */
        while (error_count < 3) {
            int t = 1000000;
            while (t--) {
                status = inb(ATA_REG_STATUS);
                if (status & ATA_SR_ERR) break;
                if (!(status & ATA_SR_BSY) && (status & ATA_SR_DRQ)) break;
            }

            if (status & ATA_SR_ERR) {
                error_count++;
                for (volatile int k = 0; k < 10000; k++);
                continue;
            }
            if (t > 0) {
                outsw(ATA_REG_DATA, sector_buffer, 256);
                break;
            }

            error_count++;
            for (volatile int k = 0; k < 10000; k++);
        }

        if (error_count >= 3) {
            dbg_msg("disk", "ata write timeout after 3 retries");
            return false;
        }

        /* Wait for the controller to finish committing the sector. */
        timeout = 1000000;
        while (timeout--) {
            status = inb(ATA_REG_STATUS);
            if (status & ATA_SR_ERR) {
                dbg_msg("disk", "ata write error");
                return false;
            }
            if (!(status & ATA_SR_BSY)) break;
        }
        if (status & ATA_SR_BSY) return false;
    }
    needs_flush[drive] = true;
    return true;
}

static bool ata_wait_idle(void)
{
    for (uint32_t i = 0; i < 5000; i++) {
        uint8_t status = inb(ATA_REG_STATUS);
        if (!status || status == 0xFF) return false;
        if (!(status & ATA_SR_BSY)) return !(status & (ATA_SR_DRQ | ATA_SR_ERR | 0x20));
        if (!pit_delay_ms(1)) break;
    }
    return false;
}

bool disk_sync(void)
{
#ifdef AG_NATIVE64
    if (g_root_drive == DISK_NVME) return nvme_sync();
    if (g_root_drive == DISK_USB) return usb_disk_sync();
#endif
    /* The EFI boot module is RAM. Only flush real disks we wrote to. */
    for (uint32_t drive = 0; drive < 2; drive++) {
        if (!needs_flush[drive]) continue;
        if (g_disk_ahci) {
            if (ahci_flush_cache(g_ahci_drive_map[drive]) != 0) return false;
        } else {
            outb(ATA_REG_DEVICE, drive == 0 ? 0xE0 : 0xF0);
            for (int i = 0; i < 4; i++) inb(0x3F6); /* device select delay */
            if (!ata_wait_idle()) return false;
            outb(ATA_REG_COMMAND, 0xE7); /* ATA FLUSH CACHE */
            for (int i = 0; i < 4; i++) inb(0x3F6);
            if (!ata_wait_idle()) return false;
        }
        needs_flush[drive] = false;
    }
    return true;
}

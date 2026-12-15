#ifndef DISK_H
#define DISK_H

#include <stdint.h>
#include <stdbool.h>

/* Drive that holds the root filesystem. Set during ext2 probing so the
 * kernel can boot from any ATA drive (e.g. FAT ESP on drive 0, ext2 on
 * drive 1 in the UEFI setup). */
extern uint32_t g_root_drive;

/* The EFI loader can supply an ext2 image as a Multiboot module. Its RAM
 * copy stays available after firmware USB/disk services have shut down. */
#define DISK_BOOT_DRIVE 2u
#ifdef AG_NATIVE64
#define DISK_NVME 3u
#define DISK_USB 4u
bool nvme_init(void);
bool nvme_io(uint32_t, void *, uint32_t, bool);
bool nvme_sync(void);
bool usb_disk_init(void);
bool usb_disk_io(uint32_t, void *, uint32_t, bool);
bool usb_disk_sync(void);
#endif
bool disk_boot_module_init(uint32_t mb_magic, uint32_t mb_info_addr);

bool disk_read(uint32_t lba, uint8_t *buffer, uint32_t sector_count);
bool disk_read_ex(uint32_t drive, uint32_t lba, uint8_t *buffer, uint32_t sector_count);
bool disk_write_ex(uint32_t drive, uint32_t lba, const uint8_t *buffer, uint32_t sector_count);
bool disk_drive_present(uint32_t drive);
bool disk_sync(void);

/* Select the AHCI backend for drives 0/1 (SATA machines). Must run after
 * memory_init() and before probe_ext2_partition(). Falls back to the
 * legacy PIO ATA backend when no AHCI controller is present. */
bool disk_ahci_init(void);

#endif

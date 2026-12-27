#include <stdint.h>
#include <stdbool.h>
#include "../include/ext2.h"
#include "../include/debug.h"
#include "../include/disk.h"
#include "string.h"
#include "../include/fs_runtime.h"

bool bc_read_block(uint32_t block_id, uint8_t *buf);
bool bc_write_block(uint32_t block_id, const uint8_t *buf);

uint32_t g_block_size = 1024;
uint32_t g_inode_size = 128;
uint32_t g_inodes_per_group = 0;
uint32_t g_inodes_per_block = 0;

// ==================== 【核心新增 1】: MBR 结构体与全局变量 ====================
uint32_t ext2_start_lba = 0; // 全局变量：Ext2 分区在磁盘上的起始绝对 LBA

struct mbr_partition {
    uint8_t  boot_indicator;   
    uint8_t  start_head;       
    uint8_t  start_sector;     
    uint8_t  start_cylinder;   
    uint8_t  partition_type;   // 分区类型 (Linux Ext 系列通常是 0x83)
    uint8_t  end_head;
    uint8_t  end_sector;
    uint8_t  end_cylinder;
    uint32_t start_lba;        // 关键：该分区的绝对起始 LBA
    uint32_t total_sectors;    
} __attribute__((packed));

struct mbr_sector {
    uint8_t             boot_code[446];       
    struct mbr_partition partitions[4];        
    uint16_t            signature;            // 0xAA55
} __attribute__((packed));

 

/* The block cache holds 1 KiB lines and each kernel bounds its GDT storage.
 * Reject other layouts before putting any of their metadata in the cache. */
static bool supported_root(const struct ext2_superblock *sb) {
    if (sb->s_magic != 0xef53 || sb->s_log_block_size || sb->s_first_data_block != 1 ||
        (sb->s_rev_level && sb->s_inode_size != sizeof(struct ext2_inode)) ||
        (sb->s_feature_incompat & ~2u) || (sb->s_feature_ro_compat & ~3u) ||
        (sb->s_feature_compat & 4u) || !sb->s_blocks_per_group ||
        sb->s_blocks_per_group > 8192 || !sb->s_inodes_per_group ||
        sb->s_inodes_per_group > 8192 || sb->s_inodes_per_group % 8 ||
        sb->s_blocks_count < 4 || sb->s_inodes_count < 11) return false;
    uint32_t groups = 1 + (sb->s_blocks_count - 2) / sb->s_blocks_per_group;
    return ext2_gdt_blocks(sb) <= EXT2_GDT_BLOCKS &&
           2 + ext2_gdt_blocks(sb) <= sb->s_blocks_count &&
           sb->s_inodes_count <= groups * sb->s_inodes_per_group;
}

static bool try_root(uint32_t drive, struct ext2_superblock *sb, bool explicit_disk) {
    struct mbr_sector mbr;
    if (!disk_drive_present(drive) || !disk_read_ex(drive, 0, (uint8_t *)&mbr, 1)) return false;
    uint32_t lba = 0, sectors = UINT32_MAX;
    if (mbr.signature == 0xaa55) {
        for (int i = 0; i < 4; i++) {
            if (mbr.partitions[i].partition_type != 0x83) continue;
            lba = mbr.partitions[i].start_lba;
            sectors = mbr.partitions[i].total_sectors;
            break;
        }
    }
    if (lba > 0x0fffffffu - 4 || !disk_read_ex(drive, lba + 2, (uint8_t *)sb, 2) ||
        !supported_root(sb) || sb->s_blocks_count > sectors / 2 ||
        sb->s_blocks_count > (0x10000000u - lba) / 2) return false;
    /* Never adopt an unrelated ext2 disk just because a SATA port is present. */
    if (explicit_disk && ((strncmp(sb->s_volume_name, "AKAOS", 6) && strncmp(sb->s_volume_name, "ANTIGRAVITY", 12)) || sb->s_state != 1))
        return false;
    g_root_drive = drive;
    ext2_start_lba = lba;
    dbg_kv("fs", "ext2 found on drive", drive);
    dbg_kv("fs", "ext2_start_lba", lba);
    return true;
}

bool probe_ext2_partition(int requested_drive, struct ext2_superblock *sb) {
    if (requested_drive >= 0) {
        if (try_root(requested_drive, sb, true)) return true;
        dbg_warn("fs", "requested root unavailable, only RAM fallback allowed");
    }
    if (disk_drive_present(DISK_BOOT_DRIVE)) return try_root(DISK_BOOT_DRIVE, sb, false);
    return requested_drive < 0 && (try_root(0, sb, false) || try_root(1, sb, false));
}

/**
 * 初始化块大小 (从超级块读取)
 */
void fs_init(struct ext2_superblock *sb) {
    // Ext2 块大小计算公式: 1024 << s_log_block_size
    g_block_size = 1024 << sb->s_log_block_size;

    if (sb->s_rev_level >= 1) {
        g_inode_size = sb->s_inode_size;
    } else {
        g_inode_size = 128;
    }
    
    g_inodes_per_group = sb->s_inodes_per_group;
    g_inodes_per_block = g_block_size / g_inode_size;
    
    dbg_kv("fs", "block_size", g_block_size);
    dbg_kv("fs", "inode_size", g_inode_size);
}


/**
 * 块读取接口
 * block_id: 逻辑块号
 * buffer:   目标缓冲区
 *
 * All reads go through the buffer cache (see fs/buffer.c).
 */
void read_fs_block(uint32_t block_id, uint8_t *buf)
{
    if (block_id > 0x100000) { 
        dbg_msg("fs", "invalid block id");
        dbg_hex("fs", block_id);
        while(1); 
    }

    if (!bc_read_block(block_id, buf)) {
        dbg_msg("fs", "block read failed");
        while(1);
    }
}

/**
 * 块写入接口
 * block_id: 逻辑块号
 * buffer:   源缓冲区
 *
 * Writes go through the buffer cache (write-back) and are flushed to the
 * disk by buffer_sync().
 */
void write_fs_block(uint32_t block_id, const uint8_t *buf)
{
    if (block_id > 0x100000) {
        dbg_msg("fs", "invalid block id");
        dbg_hex("fs", block_id);
        while(1);
    }

    if (!bc_write_block(block_id, buf)) {
        dbg_msg("fs", "block write failed");
    }
}

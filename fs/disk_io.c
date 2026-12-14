#include <stdint.h>
#include <stdbool.h>
#include "../include/ext2.h"
#include "../include/debug.h"
#include "../include/disk.h"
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

 

// ==================== 【核心新增 2】: 动态探测分区函数 ====================
/*
 * Scan the ATA drives for an ext2 filesystem and remember which one holds
 * the root. The UEFI setup attaches the FAT ESP as drive 0 and a.img as
 * drive 1, while the BIOS setup has ext2 on drive 0 — probing both keeps
 * either path working. On success g_root_drive/ext2_start_lba are set and
 * the function returns; otherwise the legacy defaults are kept.
 */
void probe_ext2_partition(void) {
    uint8_t mbr_buffer[512];
    uint8_t sb_buffer[1024];

    /* The firmware-loaded image makes a USB-only boot independent of a
     * native USB storage driver and avoids touching an internal disk. */
    const uint32_t drives[] = {DISK_BOOT_DRIVE, 0, 1};
    for (uint32_t index = 0; index < sizeof(drives) / sizeof(drives[0]); index++) {
        uint32_t drive = drives[index];
        if (!disk_drive_present(drive)) {
            dbg_kv("fs", "drive absent", drive);
            continue;
        }

        // 读取该磁盘第一个物理扇区 (LBA 0)
        uint32_t lba = 0;
        if (disk_read_ex(drive, 0, mbr_buffer, 1)) {
            struct mbr_sector *mbr = (struct mbr_sector *)mbr_buffer;

            // 如果 MBR 签名有效，就去遍历分区表
            if (mbr->signature == 0xAA55) {
                for (int i = 0; i < 4; i++) {
                    if (mbr->partitions[i].partition_type == 0x83) {
                        lba = mbr->partitions[i].start_lba;
                        break;
                    }
                }
            }
        }

        // 超级块位于字节偏移 1024 处 = LBA lba+2，验证 ext2 魔数
        if (disk_read_ex(drive, lba + 2, sb_buffer, 2)) {
            struct ext2_superblock *sb = (struct ext2_superblock *)sb_buffer;
            if (sb->s_magic == 0xEF53) {
                g_root_drive = drive;
                ext2_start_lba = lba;
                dbg_kv("fs", "ext2 found on drive", drive);
                dbg_kv("fs", "ext2_start_lba", ext2_start_lba);
                return;
            }
        }
        dbg_kv("fs", "no ext2 on drive", drive);
    }

    // 降级处理：没找到 ext2，保持裸镜像默认值（根将回退到 ramfs）
    g_root_drive = 0;
    ext2_start_lba = 0;
    dbg_msg("fs", "no ext2 found on any drive, defaulting to raw lba 0");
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
    
    // 3. 预计算每个块能存多少个 Inode，这样读取时就不需要实时做除法了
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

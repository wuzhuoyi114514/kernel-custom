#include <stdint.h>
#include <stdbool.h>
#include "../include/ext2.h"
#include "../include/debug.h"
#include "../include/fs_runtime.h"
#include "../include/string.h"
#include "../include/memory.h"

/*
 * Ext2 write support for the current driver API.
 *
 * The existing read-only driver keeps the primary superblock (g_sb) and the
 * primary group-descriptor table (fs_gdt, group 0) in memory. To stay
 * consistent we:
 *   - allocate inodes and data blocks from block group 0 exclusively,
 *   - update only the primary superblock and primary GDT (backup copies are
 *     left untouched; e2fsck can reconcile them),
 *   - route every block read/write through the buffer cache (fs/buffer.c).
 */

extern uint32_t ext2_lookup(uint32_t dir_inode_num, const char *name);

/* ---- inode read-back-and-write helper (mirrors inode.c layout math) ---- */
static void write_inode(uint32_t inode_num, const struct ext2_inode *in) {
    if (inode_num == 0 || inode_num > g_sb->s_inodes_count) return;

    __attribute__((aligned(8))) static uint8_t inode_blk[4096];

    uint32_t idx = inode_num - 1;
    uint32_t inodes_per_block = g_block_size / g_inode_size;
    uint32_t block_num = fs_gdt[0].bg_inode_table + idx / inodes_per_block;
    uint32_t offset = (idx % inodes_per_block) * g_inode_size;

    read_fs_block(block_num, inode_blk);
    memcpy(inode_blk + offset, in, sizeof(struct ext2_inode));
    write_fs_block(block_num, inode_blk);
}

/* Persist the in-memory primary superblock and GDT back to disk. */
static void write_superblock(void) {
    /* For 1 KiB blocks the superblock lives in block s_first_data_block. */
    write_fs_block(g_sb->s_first_data_block, (const uint8_t *)g_sb);
}

static void write_gdt(void) {
    write_fs_block(g_sb->s_first_data_block + 1, (const uint8_t *)fs_gdt);
}

/* ---- bitmap allocation (group 0) ---- */
static int bitmap_find_free(const uint8_t *bm, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (!(bm[i >> 3] & (1u << (i & 7))))
            return (int)i;
    }
    return -1;
}

static void bitmap_set(uint8_t *bm, uint32_t bit) {
    bm[bit >> 3] |= (1u << (bit & 7));
}

/* Allocate a free inode in group 0. Returns inode number or 0. */
static uint32_t alloc_inode(void) {
    __attribute__((aligned(8))) static uint8_t bm[4096];
    read_fs_block(fs_gdt[0].bg_inode_bitmap, bm);

    uint32_t limit = g_sb->s_inodes_per_group;
    int bit = bitmap_find_free(bm, limit);
    if (bit < 0) return 0;

    bitmap_set(bm, (uint32_t)bit);
    write_fs_block(fs_gdt[0].bg_inode_bitmap, bm);

    return (uint32_t)bit + 1; /* group 0: inode number = bit + 1 */
}

/* Allocate a free data block in group 0. Returns block number or 0. */
static uint32_t alloc_block(void) {
    __attribute__((aligned(8))) static uint8_t bm[4096];
    read_fs_block(fs_gdt[0].bg_block_bitmap, bm);

    uint32_t limit = g_sb->s_blocks_per_group;
    int bit = bitmap_find_free(bm, limit);
    if (bit < 0) return 0;

    bitmap_set(bm, (uint32_t)bit);
    write_fs_block(fs_gdt[0].bg_block_bitmap, bm);

    /* group 0: block number = first_data_block + bit */
    return g_sb->s_first_data_block + (uint32_t)bit;
}

static uint32_t dirent_size(uint32_t name_len) {
    return 8 + ((name_len + 3) & ~3u);
}

/*
 * Insert a directory entry (name -> child_ino) into the directory `dir`.
 * Splits slack in an existing entry, reuses a deleted slot, or appends a
 * fresh block if needed. Returns true on success.
 */
static bool dir_insert(struct ext2_inode *dir, const char *name,
                       uint32_t child_ino, uint8_t file_type) {
    __attribute__((aligned(8))) static uint8_t blk[4096];

    uint32_t name_len = (uint32_t)strlen(name);
    uint32_t needed = dirent_size(name_len);

    for (uint32_t bi = 0; bi < 12; bi++) {
        uint32_t block_id = dir->i_block[bi];

        if (block_id == 0) {
            /* No more allocated blocks: append a new one holding this entry. */
            uint32_t nb = alloc_block();
            if (nb == 0) return false;

            memset(blk, 0, g_block_size);
            struct ext2_dir_entry_2 *e = (struct ext2_dir_entry_2 *)blk;
            e->inode = child_ino;
            e->rec_len = (uint16_t)g_block_size;
            e->name_len = (uint8_t)name_len;
            e->file_type = file_type;
            memcpy(e->name, name, name_len);
            write_fs_block(nb, blk);

            dir->i_block[bi] = nb;
            dir->i_size += g_block_size;
            dir->i_blocks += g_block_size / 512;
            /* account the freshly allocated block */
            fs_gdt[0].bg_free_blocks_count--;
            g_sb->s_free_blocks_count--;
            return true;
        }

        read_fs_block(block_id, blk);

        uint32_t off = 0;
        while (off < g_block_size) {
            struct ext2_dir_entry_2 *e = (struct ext2_dir_entry_2 *)(blk + off);
            if (e->rec_len == 0 || e->rec_len > g_block_size) break;

            if (e->inode == 0) {
                /* Deleted slot: reuse if it is large enough. */
                if (e->rec_len >= needed) {
                    e->inode = child_ino;
                    e->name_len = (uint8_t)name_len;
                    e->file_type = file_type;
                    memcpy(e->name, name, name_len);
                    write_fs_block(block_id, blk);
                    return true;
                }
            } else {
                uint32_t used = dirent_size(e->name_len);
                if (e->rec_len >= used + needed) {
                    uint32_t remain = e->rec_len - used;
                    e->rec_len = (uint16_t)used;

                    struct ext2_dir_entry_2 *ne =
                        (struct ext2_dir_entry_2 *)(blk + off + used);
                    ne->inode = child_ino;
                    ne->rec_len = (uint16_t)remain;
                    ne->name_len = (uint8_t)name_len;
                    ne->file_type = file_type;
                    memcpy(ne->name, name, name_len);
                    write_fs_block(block_id, blk);
                    return true;
                }
            }
            off += e->rec_len;
        }
    }

    return false; /* directory full (indirect blocks unsupported) */
}

/*
 * Create a regular file `name` inside the directory `parent_inode_num`.
 * Returns the new inode number, or 0 on failure.
 */
uint32_t ext2_create(uint32_t parent_inode_num, const char *name) {
    if (!name || name[0] == '\0' || !g_sb || !fs_gdt) return 0;

    uint32_t name_len = (uint32_t)strlen(name);
    if (name_len > 255) return 0;

    if (ext2_lookup(parent_inode_num, name) != 0) {
        dbg_msg("ext2", "create: name already exists");
        return 0;
    }

    struct ext2_inode parent;
    read_inode(parent_inode_num, g_sb, fs_gdt, &parent);
    if ((parent.i_mode & EXT2_S_IFMT) != EXT2_S_IFDIR) {
        dbg_msg("ext2", "create: parent not a directory");
        return 0;
    }

    uint32_t new_ino = alloc_inode();
    if (new_ino == 0) { dbg_msg("ext2", "create: no free inode"); return 0; }

    struct ext2_inode ni;
    memset(&ni, 0, sizeof(ni));
    ni.i_mode = (uint16_t)(EXT2_S_IFREG | 0x1A4); /* regular, rw-r--r-- */
    ni.i_size = 0;
    ni.i_links_count = 1;
    ni.i_blocks = 0;
    write_inode(new_ino, &ni);

    if (!dir_insert(&parent, name, new_ino, EXT2_FT_REG_FILE)) {
        dbg_msg("ext2", "create: parent directory full");
        return 0;
    }
    write_inode(parent_inode_num, &parent);

    fs_gdt[0].bg_free_inodes_count--;
    g_sb->s_free_inodes_count--;
    write_gdt();
    write_superblock();

    return new_ino;
}

uint32_t ext2_mkdir(uint32_t parent_inode_num, const char *name) {
    if (!name || name[0] == '\0' || !g_sb || !fs_gdt) return 0;

    uint32_t name_len = (uint32_t)strlen(name);
    if (name_len > 255) return 0;

    /* Refuse if an entry with this name already exists. */
    if (ext2_lookup(parent_inode_num, name) != 0) {
        dbg_msg("ext2", "mkdir: name already exists");
        return 0;
    }

    struct ext2_inode parent;
    read_inode(parent_inode_num, g_sb, fs_gdt, &parent);
    if ((parent.i_mode & EXT2_S_IFMT) != EXT2_S_IFDIR) {
        dbg_msg("ext2", "mkdir: parent not a directory");
        return 0;
    }

    /* 1. Allocate inode + data block for the new directory. */
    uint32_t new_ino = alloc_inode();
    if (new_ino == 0) { dbg_msg("ext2", "mkdir: no free inode"); return 0; }

    uint32_t new_block = alloc_block();
    if (new_block == 0) { dbg_msg("ext2", "mkdir: no free block"); return 0; }

    /* 2. Build the "." and ".." entries in the new directory block. */
    __attribute__((aligned(8))) static uint8_t dblk[4096];
    memset(dblk, 0, g_block_size);

    struct ext2_dir_entry_2 *dot = (struct ext2_dir_entry_2 *)dblk;
    dot->inode = new_ino;
    dot->rec_len = 12;
    dot->name_len = 1;
    dot->file_type = EXT2_FT_DIR;
    dot->name[0] = '.';

    struct ext2_dir_entry_2 *dotdot = (struct ext2_dir_entry_2 *)(dblk + 12);
    dotdot->inode = parent_inode_num;
    dotdot->rec_len = (uint16_t)(g_block_size - 12);
    dotdot->name_len = 2;
    dotdot->file_type = EXT2_FT_DIR;
    dotdot->name[0] = '.';
    dotdot->name[1] = '.';

    write_fs_block(new_block, dblk);

    /* 3. Initialize and write the new directory inode. */
    struct ext2_inode ni;
    memset(&ni, 0, sizeof(ni));
    ni.i_mode = (uint16_t)(EXT2_S_IFDIR | 0x1ED); /* dir, rwxr-xr-x */
    ni.i_size = g_block_size;
    ni.i_links_count = 2;               /* "." + entry in parent */
    ni.i_blocks = g_block_size / 512;
    ni.i_block[0] = new_block;
    write_inode(new_ino, &ni);

    /* 4. Add the entry into the parent directory. */
    if (!dir_insert(&parent, name, new_ino, EXT2_FT_DIR)) {
        dbg_msg("ext2", "mkdir: parent directory full");
        return 0;
    }

    /* 5. Parent gains a link via the child's ".." entry. */
    parent.i_links_count++;
    write_inode(parent_inode_num, &parent);

    /* 6. Update group descriptor + superblock accounting. */
    fs_gdt[0].bg_free_inodes_count--;
    fs_gdt[0].bg_free_blocks_count--;   /* the new_block */
    fs_gdt[0].bg_used_dirs_count++;
    g_sb->s_free_inodes_count--;
    g_sb->s_free_blocks_count--;

    write_gdt();
    write_superblock();

    dbg_kv("ext2", "mkdir new inode", new_ino);
    return new_ino;
}

/*
 * Truncate the file to zero length, freeing all data blocks (direct and
 * single indirect) back to the group-0 block bitmap.
 */
bool ext2_truncate(uint32_t inode_num) {
    if (!g_sb || !fs_gdt || inode_num == 0) return false;

    struct ext2_inode inode;
    read_inode(inode_num, g_sb, fs_gdt, &inode);
    if ((inode.i_mode & EXT2_S_IFMT) != EXT2_S_IFREG) return false;

    uint32_t ptrs_per_block = g_block_size / 4;

    /* Free direct data blocks. */
    for (uint32_t i = 0; i < 12; i++) {
        if (inode.i_block[i] == 0) continue;

        __attribute__((aligned(8))) static uint8_t bm[4096];
        uint32_t blk = inode.i_block[i];
        if (blk >= g_sb->s_first_data_block &&
            blk < g_sb->s_first_data_block + g_sb->s_blocks_per_group) {
            uint32_t bit = blk - g_sb->s_first_data_block;
            read_fs_block(fs_gdt[0].bg_block_bitmap, bm);
            bm[bit >> 3] &= (uint8_t)~(1u << (bit & 7));
            write_fs_block(fs_gdt[0].bg_block_bitmap, bm);
            fs_gdt[0].bg_free_blocks_count++;
            g_sb->s_free_blocks_count++;
        }
        inode.i_block[i] = 0;
    }

    /* Free single-indirect table and its data blocks. */
    if (inode.i_block[12] != 0) {
        __attribute__((aligned(8))) static uint8_t ibuf[4096];
        read_fs_block(inode.i_block[12], ibuf);
        uint32_t *entries = (uint32_t *)ibuf;

        __attribute__((aligned(8))) static uint8_t bm[4096];
        for (uint32_t i = 0; i < ptrs_per_block; i++) {
            uint32_t blk = entries[i];
            if (blk == 0) continue;
            if (blk >= g_sb->s_first_data_block &&
                blk < g_sb->s_first_data_block + g_sb->s_blocks_per_group) {
                uint32_t bit = blk - g_sb->s_first_data_block;
                read_fs_block(fs_gdt[0].bg_block_bitmap, bm);
                bm[bit >> 3] &= (uint8_t)~(1u << (bit & 7));
                write_fs_block(fs_gdt[0].bg_block_bitmap, bm);
                fs_gdt[0].bg_free_blocks_count++;
                g_sb->s_free_blocks_count++;
            }
        }

        uint32_t ib = inode.i_block[12];
        if (ib >= g_sb->s_first_data_block &&
            ib < g_sb->s_first_data_block + g_sb->s_blocks_per_group) {
            uint32_t bit = ib - g_sb->s_first_data_block;
            read_fs_block(fs_gdt[0].bg_block_bitmap, bm);
            bm[bit >> 3] &= (uint8_t)~(1u << (bit & 7));
            write_fs_block(fs_gdt[0].bg_block_bitmap, bm);
            fs_gdt[0].bg_free_blocks_count++;
            g_sb->s_free_blocks_count++;
        }
        inode.i_block[12] = 0;
    }

    inode.i_size = 0;
    inode.i_blocks = 0;
    write_inode(inode_num, &inode);

    write_gdt();
    write_superblock();
    return true;
}

/* ---- block resolution helper for write ---- */

/*
 * Resolve block_index for writing. If the block doesn't exist yet,
 * allocate it. Handles direct (0-11) and single indirect blocks.
 * Returns the physical block number, or 0 on failure.
 */
static uint32_t write_get_block(struct ext2_inode *inode, uint32_t block_index) {
    uint32_t block_size = g_block_size;
    uint32_t ptrs_per_block = block_size / 4;  /* 256 for 1 KiB blocks */

    if (block_index < 12) {
        if (inode->i_block[block_index] == 0) {
            uint32_t nb = alloc_block();
            if (nb == 0) return 0;
            inode->i_block[block_index] = nb;
        }
        return inode->i_block[block_index];
    }

    /* Single indirect block */
    if (block_index < 12 + ptrs_per_block) {
        if (inode->i_block[12] == 0) {
            uint32_t ib = alloc_block();
            if (ib == 0) return 0;
            inode->i_block[12] = ib;
            /* Zero the fresh indirect block */
            __attribute__((aligned(8))) static uint8_t zblk[4096];
            memset(zblk, 0, block_size);
            write_fs_block(ib, zblk);
        }
        /* Read/allocate the target data block via the indirect table */
        __attribute__((aligned(8))) static uint8_t ibuf[4096];
        read_fs_block(inode->i_block[12], ibuf);
        uint32_t *entries = (uint32_t *)ibuf;
        uint32_t entry_index = block_index - 12;
        if (entries[entry_index] == 0) {
            uint32_t nb = alloc_block();
            if (nb == 0) return 0;
            entries[entry_index] = nb;
            write_fs_block(inode->i_block[12], ibuf);
        }
        return entries[entry_index];
    }

    /* Double/triple indirect not yet supported */
    return 0;
}

/*
 * Write `size` bytes from `buffer` into the file at `offset`.
 * Allocates data blocks as needed and updates i_size/i_blocks.
 * Returns true on success.
 */
bool ext2_write_file(uint32_t inode_num, uint32_t offset, uint32_t size,
                     const uint8_t *buffer) {
    if (!buffer || size == 0) return true;
    if (!g_sb || !fs_gdt || inode_num == 0) return false;

    struct ext2_inode inode;
    read_inode(inode_num, g_sb, fs_gdt, &inode);
    if ((inode.i_mode & EXT2_S_IFMT) != EXT2_S_IFREG) return false;

    uint32_t block_size = g_block_size;
    uint32_t bytes_written = 0;
    bool modified = false;

    while (bytes_written < size) {
        uint32_t file_pos = offset + bytes_written;
        uint32_t block_index = file_pos / block_size;
        uint32_t block_offset = file_pos % block_size;
        uint32_t to_copy = block_size - block_offset;
        if (to_copy > (size - bytes_written))
            to_copy = size - bytes_written;

        uint32_t block_id = write_get_block(&inode, block_index);
        if (block_id == 0) return false;

        /* Read-modify-write: the block may contain old data. */
        __attribute__((aligned(8))) static uint8_t wblk[4096];
        read_fs_block(block_id, wblk);
        memcpy(wblk + block_offset, buffer + bytes_written, to_copy);
        write_fs_block(block_id, wblk);

        bytes_written += to_copy;
        modified = true;
    }

    if (modified) {
        uint32_t new_size = offset + size;
        if (new_size > inode.i_size) {
            inode.i_size = new_size;
        }
        inode.i_blocks = (inode.i_size + block_size - 1) / block_size * (block_size / 512);
        write_inode(inode_num, &inode);
    }

    return true;
}
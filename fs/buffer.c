#include <stdint.h>
#include <stdbool.h>
#include "../include/debug.h"
#include "../include/disk.h"
#include "../include/fs_runtime.h"
#include "../include/string.h"

/*
 * Small block buffer cache (write-back).
 *
 * read_fs_block()/write_fs_block() in disk_io.c funnel through here so that
 * metadata (superblock, GDT, bitmaps, inode tables, directory blocks) and
 * file data blocks are only read from disk once and modified blocks are
 * flushed on buffer_sync().
 *
 * Cache lines are sized for the current driver's 1 KiB block size (the ext2
 * image uses 1024-byte blocks). See fs_runtime.h:g_block_size.
 */

#define BC_ENTRIES  128   /* 128 * 1024 = 128 KiB of cached blocks */

typedef struct {
    uint32_t block_id;
    bool     valid;
    bool     dirty;
    uint32_t age;         /* bumped on every access, used for eviction */
    uint8_t  data[1024];
} bc_entry_t;

static bc_entry_t g_bc[BC_ENTRIES];
static uint32_t   g_bc_age = 0;
static bool       g_bc_init = false;

static bc_entry_t *bc_lookup(uint32_t block_id) {
    for (uint32_t i = 0; i < BC_ENTRIES; i++) {
        if (g_bc[i].valid && g_bc[i].block_id == block_id) {
            return &g_bc[i];
        }
    }
    return NULL;
}

/* Flush a single cache entry back to disk. */
static void bc_flush_entry(bc_entry_t *e) {
    if (!e->valid || !e->dirty) return;

    uint32_t sectors = g_block_size / 512;
    uint32_t lba = e->block_id * sectors;
    if (!disk_write_ex(g_root_drive, ext2_start_lba + lba, e->data, sectors)) {
        dbg_kv("bc", "flush failed block", e->block_id);
        return;
    }
    e->dirty = false;
}

static void bc_init(void) {
    if (g_bc_init) return;
    for (uint32_t i = 0; i < BC_ENTRIES; i++) {
        g_bc[i].block_id = 0;
        g_bc[i].valid = false;
        g_bc[i].dirty = false;
        g_bc[i].age = 0;
    }
    g_bc_init = true;
}

/* Find a victim entry: prefer unused, then the least-recently-accessed
   clean entry; fall back to the oldest dirty entry (flushed below). */
static bc_entry_t *bc_victim(void) {
    bc_entry_t *oldest = NULL;

    for (uint32_t i = 0; i < BC_ENTRIES; i++) {
        if (!g_bc[i].valid) return &g_bc[i];
        if (g_bc[i].dirty) continue;
        if (!oldest || g_bc[i].age < oldest->age) oldest = &g_bc[i];
    }

    if (oldest) return oldest;

    /* Everything is dirty: evict the oldest dirty entry. */
    for (uint32_t i = 0; i < BC_ENTRIES; i++) {
        if (!oldest || g_bc[i].age < oldest->age) oldest = &g_bc[i];
    }
    return oldest;
}

bool bc_read_block(uint32_t block_id, uint8_t *buf) {
    if (!buf || g_block_size > sizeof(g_bc[0].data)) return false;
    bc_init();

    bc_entry_t *e = bc_lookup(block_id);
    if (e) {
        e->age = ++g_bc_age;
        memcpy(buf, e->data, g_block_size);
        return true;
    }

    e = bc_victim();
    bc_flush_entry(e);

    uint32_t sectors = g_block_size / 512;
    uint32_t lba = block_id * sectors;
    if (!disk_read_ex(g_root_drive, ext2_start_lba + lba, e->data, sectors)) {
        dbg_kv("bc", "read failed block", block_id);
        e->valid = false;
        return false;
    }

    e->block_id = block_id;
    e->valid = true;
    e->dirty = false;
    e->age = ++g_bc_age;
    memcpy(buf, e->data, g_block_size);
    return true;
}

bool bc_write_block(uint32_t block_id, const uint8_t *buf) {
    if (!buf || g_block_size > sizeof(g_bc[0].data)) return false;
    bc_init();

    bc_entry_t *e = bc_lookup(block_id);
    if (!e) {
        e = bc_victim();
        bc_flush_entry(e);
        e->valid = false; /* read the fresh copy below */
    }

    /* Read-modify-write: only the bytes the caller supplied are replaced. */
    if (!e->valid) {
        uint32_t sectors = g_block_size / 512;
        uint32_t lba = block_id * sectors;
        if (!disk_read_ex(g_root_drive, ext2_start_lba + lba, e->data, sectors)) {
            dbg_kv("bc", "write read-back failed block", block_id);
            e->valid = false;
            return false;
        }
        e->block_id = block_id;
        e->valid = true;
    }

    memcpy(e->data, buf, g_block_size);
    e->dirty = true;
    e->age = ++g_bc_age;
    return true;
}

bool buffer_sync(void) {
    bc_init();
    bool ok = true;
    for (uint32_t i = 0; i < BC_ENTRIES; i++) {
        bc_flush_entry(&g_bc[i]);
        if (g_bc[i].dirty) ok = false;
    }
    return ok && disk_sync();
}

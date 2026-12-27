/* Callers serialize mutations (syscall gate on i386, kernel lock on x86-64).
 * Scratch blocks stay outside the 4 KiB task stack. The mount check requires
 * 1 KiB blocks, 128 byte inodes and a bounded group descriptor table. */
#include "ext2.h"
#include "fs_runtime.h"
#include "rtc.h"
#include "string.h"
#include "errno.h"

#define BLOCK 1024u
#define PTRS (BLOCK / sizeof(uint32_t))
#define MAX_BLOCKS (12 + PTRS + PTRS * PTRS)
#define KIND(i) ((i).i_mode & EXT2_S_IFMT)

typedef struct ext2_inode inode_t;
typedef struct ext2_dir_entry_2 entry_t;

static void put_inode(uint32_t ino, const inode_t *inode) {
    static uint8_t block[BLOCK];
    uint32_t group = (ino - 1) / g_sb->s_inodes_per_group;
    uint32_t index = (ino - 1) % g_sb->s_inodes_per_group;
    uint32_t table = fs_gdt[group].bg_inode_table + index / g_inodes_per_block;
    read_fs_block(table, block);
    memcpy(block + (index % g_inodes_per_block) * g_inode_size, inode, sizeof(*inode));
    write_fs_block(table, block);
}

static void put_counts(void) {
    for (unsigned i = 0; i < ext2_gdt_blocks(g_sb); i++)
        write_fs_block(2 + i, (const uint8_t *)fs_gdt + i * BLOCK);
    write_fs_block(1, (const uint8_t *)g_sb);
}

/* Keep the bitmap, group and global counts together, including rollback. */
static uint32_t allocate(bool inode) {
    static uint8_t map[BLOCK];
    static const uint8_t zero[BLOCK];
    uint32_t per = inode ? g_sb->s_inodes_per_group : g_sb->s_blocks_per_group;
    uint32_t count = inode ? g_sb->s_inodes_count : g_sb->s_blocks_count - 1;
    for (uint32_t base = 0; base < count; base += per) {
        struct ext2_group_desc *g = &fs_gdt[base / per];
        if (!(inode ? g->bg_free_inodes_count : g->bg_free_blocks_count)) continue;
        uint32_t bitmap = inode ? g->bg_inode_bitmap : g->bg_block_bitmap;
        read_fs_block(bitmap, map);
        for (uint32_t bit = 0; bit < per && base + bit < count; bit++) {
            if (map[bit / 8] & (1u << (bit % 8))) continue;
            map[bit / 8] |= 1u << (bit % 8);
            write_fs_block(bitmap, map);
            if (inode) {
                g->bg_free_inodes_count--;
                g_sb->s_free_inodes_count--;
            } else {
                g->bg_free_blocks_count--;
                g_sb->s_free_blocks_count--;
                write_fs_block(base + bit + 1, zero);
            }
            return base + bit + 1;
        }
    }
    return 0;
}

static void release(uint32_t id, bool inode) {
    static uint8_t map[BLOCK];
    if (!id || id > (inode ? g_sb->s_inodes_count : g_sb->s_blocks_count - 1)) return;
    uint32_t per = inode ? g_sb->s_inodes_per_group : g_sb->s_blocks_per_group;
    struct ext2_group_desc *g = &fs_gdt[(id - 1) / per];
    uint32_t bit = (id - 1) % per;
    uint32_t bitmap = inode ? g->bg_inode_bitmap : g->bg_block_bitmap;
    read_fs_block(bitmap, map);
    if (!(map[bit / 8] & (1u << (bit % 8)))) return;
    map[bit / 8] &= ~(1u << (bit % 8));
    write_fs_block(bitmap, map);
    if (inode) {
        g->bg_free_inodes_count++;
        g_sb->s_free_inodes_count++;
    } else {
        g->bg_free_blocks_count++;
        g_sb->s_free_blocks_count++;
    }
}

/* Prune direct and indirect blocks, retaining sparse holes. Zero the unused
 * tail of a partial block so a later extension cannot expose truncated bytes. */
static uint32_t trim_block(inode_t *inode, uint32_t id, unsigned index, unsigned size) {
    if (!id) return 0;
    if (index * BLOCK >= size) {
        release(id, false);
        inode->i_blocks -= 2;
        return 0;
    }
    if (index == size / BLOCK && size % BLOCK) {
        static uint8_t block[BLOCK];
        read_fs_block(id, block);
        memset(block + size % BLOCK, 0, BLOCK - size % BLOCK);
        write_fs_block(id, block);
    }
    return id;
}
static void trim_data(inode_t *inode, unsigned size) {
    static uint32_t top[PTRS], leaf[PTRS];
    for (unsigned i = 0; i < 12; i++)
        inode->i_block[i] = trim_block(inode, inode->i_block[i], i, size);
    bool any = false;
    if (inode->i_block[13]) read_fs_block(inode->i_block[13], (uint8_t *)top);
    for (int i = -1; i < (inode->i_block[13] ? (int)PTRS : 0); i++) {
        uint32_t table = i < 0 ? inode->i_block[12] : top[i];
        if (!table) continue;
        read_fs_block(table, (uint8_t *)leaf);
        bool keep = false;
        for (unsigned j = 0; j < PTRS; j++) {
            leaf[j] = trim_block(inode, leaf[j], 12 + (i + 1) * PTRS + j, size);
            if (leaf[j]) keep = true;
        }
        if (keep) {
            write_fs_block(table, (uint8_t *)leaf);
            if (i >= 0) any = true;
        } else {
            release(table, false);
            inode->i_blocks -= 2;
            if (i < 0) inode->i_block[12] = 0;
            else top[i] = 0;
        }
    }
    if (any) write_fs_block(inode->i_block[13], (uint8_t *)top);
    else if (inode->i_block[13]) {
        release(inode->i_block[13], false);
        inode->i_blocks -= 2;
        inode->i_block[13] = 0;
    }
    inode->i_size = size;
}

static bool mutable(const inode_t *inode) {
    return !inode->i_block[14] && !inode->i_file_acl && !(inode->i_flags & 0x1000) &&
           (KIND(*inode) == EXT2_S_IFREG || KIND(*inode) == EXT2_S_IFDIR);
}

bool ext2_owner(uint32_t ino, uint16_t uid, uint16_t gid, unsigned mode) {
    inode_t inode;
    read_inode(ino, g_sb, fs_gdt, &inode);
    if (!mutable(&inode)) return false;
    inode.i_uid = uid;
    inode.i_gid = gid;
    inode.i_mode = KIND(inode) | (mode & 07777);
    inode.i_ctime = rtc_get_epoch();
    put_inode(ino, &inode);
    return true;
}

bool ext2_chmod(uint32_t ino, unsigned mode) {
    inode_t inode;
    read_inode(ino, g_sb, fs_gdt, &inode);
    if (!mutable(&inode)) return false;
    inode.i_mode = KIND(inode) | (mode & 07777);
    inode.i_ctime = rtc_get_epoch();
    put_inode(ino, &inode);
    return true;
}

bool ext2_resize(uint32_t ino, uint32_t size) {
    inode_t inode;
    read_inode(ino, g_sb, fs_gdt, &inode);
    if (KIND(inode) != EXT2_S_IFREG || !mutable(&inode)) return false;
    if (size > MAX_BLOCKS * BLOCK) return false;
    if (size < inode.i_size || !size) trim_data(&inode, size);
    else inode.i_size = size;
    inode.i_ctime = inode.i_mtime = rtc_get_epoch();
    put_inode(ino, &inode);
    put_counts();
    return true;
}

bool ext2_truncate(uint32_t ino) {
    return ext2_resize(ino, 0);
}

bool ext2_touch(uint32_t ino) {
    inode_t inode;
    read_inode(ino, g_sb, fs_gdt, &inode);
    if (!mutable(&inode)) return false;
    inode.i_ctime = inode.i_mtime = inode.i_atime = rtc_get_epoch();
    put_inode(ino, &inode);
    return true;
}

bool ext2_utime(unsigned ino, unsigned atime, unsigned mtime) {
    inode_t inode;
    read_inode(ino, g_sb, fs_gdt, &inode);
    if (!mutable(&inode)) return false;
    inode.i_atime = atime;
    inode.i_mtime = mtime;
    inode.i_ctime = rtc_get_epoch();
    put_inode(ino, &inode);
    return true;
}

/* Allocate a complete path through the indirect tables before publishing it.
 * Each allocated table also occupies two 512-byte sectors in i_blocks. */
static uint32_t data_block(inode_t *inode, uint32_t index) {
    static uint32_t top[PTRS], leaf[PTRS];
    if (index < 12) {
        if (!inode->i_block[index]) {
            inode->i_block[index] = allocate(false);
            if (inode->i_block[index]) inode->i_blocks += 2;
        }
        return inode->i_block[index];
    }
    index -= 12;
    bool two = index >= PTRS;
    if (two) index -= PTRS;
    uint32_t outer = index / PTRS, inner = index % PTRS;
    uint32_t root = inode->i_block[13];
    uint32_t table = inode->i_block[12];
    if (two) {
        if (root) read_fs_block(root, (uint8_t *)top);
        else memset(top, 0, BLOCK);
        table = top[outer];
    }
    if (table) {
        read_fs_block(table, (uint8_t *)leaf);
        if (leaf[inner]) return leaf[inner];
    } else memset(leaf, 0, BLOCK);
    uint32_t data = allocate(false);
    if (!data) return 0;
    if (!table) {
        table = allocate(false);
        if (!table) { release(data, false); return 0; }
        if (two) {
            if (!root) {
                root = allocate(false);
                if (!root) { release(table, false); release(data, false); return 0; }
                inode->i_block[13] = root;
                inode->i_blocks += 2;
            }
            top[outer] = table;
            write_fs_block(root, (const uint8_t *)top);
        } else inode->i_block[12] = table;
        inode->i_blocks += 2;
    }
    leaf[inner] = data;
    write_fs_block(table, (const uint8_t *)leaf);
    inode->i_blocks += 2;
    return data;
}

int ext2_write_file(uint32_t ino, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    static uint8_t block[BLOCK];
    if (!size) return 0;
    if (!buffer || offset >= MAX_BLOCKS * BLOCK || size > MAX_BLOCKS * BLOCK - offset) return -1;
    inode_t inode;
    read_inode(ino, g_sb, fs_gdt, &inode);
    if (KIND(inode) != EXT2_S_IFREG || !mutable(&inode)) return -1;
    uint32_t done = 0, old_blocks = inode.i_blocks;
    while (done < size) {
        uint32_t pos = offset + done, start = pos % BLOCK, n = BLOCK - start;
        if (n > size - done) n = size - done;
        uint32_t id = data_block(&inode, pos / BLOCK);
        if (!id) break;
        if (n != BLOCK) read_fs_block(id, block);
        memcpy(block + start, buffer + done, n);
        write_fs_block(id, block);
        done += n;
    }
    if (!done) return -1;
    if (offset + done > inode.i_size) inode.i_size = offset + done;
    inode.i_mtime = inode.i_ctime = rtc_get_epoch();
    put_inode(ino, &inode);
    if (inode.i_blocks != old_blocks) put_counts();
    return (int)done;
}

/* Directory edits use stable byte offsets. After an insertion always re-read
 * the block before erasing the old name, even for two names in one directory. */
struct slot { uint32_t block, offset; };
static uint8_t dirbuf[BLOCK];

static unsigned entry_size(unsigned len) { return (8 + len + 3) & ~3u; }

static bool valid_entry(const entry_t *e, unsigned left) {
    return left >= 8 && e->rec_len <= left && !(e->rec_len & 3) &&
           e->rec_len >= entry_size(e->name_len);
}

static bool named(const entry_t *e, const char *name) {
    return e->name_len == strlen(name) && !strncmp(e->name, name, e->name_len);
}

/* With no name, look for any live child other than . and .. */
static int locate(const inode_t *dir, const char *name, struct slot *slot) {
    if (KIND(*dir) != EXT2_S_IFDIR || !mutable(dir) || dir->i_block[12] || dir->i_block[13])
        return -ENOTDIR;
    for (unsigned i = 0; i < 12 && dir->i_block[i]; i++) {
        read_fs_block(dir->i_block[i], dirbuf);
        for (unsigned pos = 0; pos < BLOCK; ) {
            entry_t *e = (entry_t *)(dirbuf + pos);
            if (!valid_entry(e, BLOCK - pos)) return -EIO;
            if (e->inode && (name ? named(e, name) : !named(e, ".") && !named(e, ".."))) {
                if (e->inode > g_sb->s_inodes_count) return -EIO;
                if (slot) *slot = (struct slot){dir->i_block[i], pos};
                return e->inode;
            }
            pos += e->rec_len;
        }
    }
    return 0;
}

static void fill(entry_t *e, uint32_t ino, const char *name, bool directory) {
    e->inode = ino;
    e->file_type = (g_sb->s_feature_incompat & 2) ? (directory ? EXT2_FT_DIR : EXT2_FT_REG_FILE) : 0;
    e->name_len = strlen(name);
    memcpy(e->name, name, e->name_len);
}

static void replace(struct slot slot, uint32_t ino) {
    read_fs_block(slot.block, dirbuf);
    entry_t *e = (entry_t *)(dirbuf + slot.offset);
    e->inode = ino;
    if (!ino) e->name_len = e->file_type = 0;
    write_fs_block(slot.block, dirbuf);
}

static bool insert(inode_t *dir, uint32_t ino, const char *name, bool directory) {
    unsigned needed = entry_size(strlen(name));
    for (unsigned i = 0; i < 12; i++) {
        uint32_t block = dir->i_block[i];
        if (!block) {
            block = allocate(false);
            if (!block) return false;
            dir->i_block[i] = block;
            dir->i_size += BLOCK;
            dir->i_blocks += 2;
            memset(dirbuf, 0, BLOCK);
            ((entry_t *)dirbuf)->rec_len = BLOCK;
        } else read_fs_block(block, dirbuf);
        for (unsigned pos = 0; pos < BLOCK; ) {
            entry_t *e = (entry_t *)(dirbuf + pos);
            if (!valid_entry(e, BLOCK - pos)) return false;
            unsigned used = e->inode ? entry_size(e->name_len) : 0;
            if (e->rec_len >= needed + used) {
                entry_t *next = (entry_t *)(dirbuf + pos + used);
                next->rec_len = e->rec_len - used;
                if (used) e->rec_len = used;
                fill(next, ino, name, directory);
                write_fs_block(block, dirbuf);
                return true;
            }
            pos += e->rec_len;
        }
    }
    return false;
}

static bool valid_name(const char *s) {
    return s && *s && strlen(s) <= VFS_NAME_MAX && !strchr(s, '/') && strcmp(s, ".") && strcmp(s, "..");
}

static uint32_t create(uint32_t parent, const char *name, bool directory) {
    inode_t dir, node = {0};
    if (!valid_name(name)) return 0;
    read_inode(parent, g_sb, fs_gdt, &dir);
    if (locate(&dir, name, NULL) != 0) return 0;
    uint32_t ino = allocate(true);
    if (!ino) return 0;
    node.i_mode = directory ? 0040755 : 0100644;
    node.i_links_count = directory ? 2 : 1;
    node.i_atime = node.i_ctime = node.i_mtime = rtc_get_epoch();
    if ((directory && (!insert(&node, ino, ".", true) || !insert(&node, parent, "..", true))) ||
        !insert(&dir, ino, name, directory)) {
        trim_data(&node, 0);
        release(ino, true);
        return 0;
    }
    if (directory) {
        dir.i_links_count++;
        fs_gdt[(ino - 1) / g_sb->s_inodes_per_group].bg_used_dirs_count++;
    }
    dir.i_ctime = dir.i_mtime = node.i_ctime;
    put_inode(ino, &node);
    put_inode(parent, &dir);
    put_counts();
    return ino;
}

uint32_t ext2_create(uint32_t parent, const char *name) { return create(parent, name, false); }
uint32_t ext2_mkdir(uint32_t parent, const char *name) { return create(parent, name, true); }

static int removable(const inode_t *node, bool directory) {
    if (!mutable(node) || !node->i_links_count) return -EACCES;
    if (directory && KIND(*node) != EXT2_S_IFDIR) return -ENOTDIR;
    if (!directory && KIND(*node) == EXT2_S_IFDIR) return -EISDIR;
    if (directory && locate(node, NULL, NULL) != 0) return -ENOTEMPTY;
    return 0;
}

static void drop_link(uint32_t ino, inode_t *node, uint32_t now) {
    node->i_ctime = now;
    if (KIND(*node) == EXT2_S_IFDIR) {
        node->i_links_count = 0;
        fs_gdt[(ino - 1) / g_sb->s_inodes_per_group].bg_used_dirs_count--;
    } else node->i_links_count--;
    if (!node->i_links_count) {
        trim_data(node, 0);
        node->i_dtime = now ? now : 1;
        release(ino, true);
    }
    put_inode(ino, node);
}

int ext2_remove(vfs_node_t *parent, const char *name, bool directory) {
    if (!valid_name(name)) return -EINVAL;
    inode_t dir, node;
    struct slot slot;
    read_inode(parent->internal_id, g_sb, fs_gdt, &dir);
    int ino = locate(&dir, name, &slot);
    if (ino <= 0) return ino ? ino : -ENOENT;
    read_inode(ino, g_sb, fs_gdt, &node);
    int result = removable(&node, directory);
    if (result) return result;
    replace(slot, 0);
    if (directory) dir.i_links_count--;
    dir.i_mtime = dir.i_ctime = rtc_get_epoch();
    put_inode(parent->internal_id, &dir);
    drop_link(ino, &node, dir.i_ctime);
    put_counts();
    return 0;
}

int ext2_rename(vfs_node_t *from, const char *old, vfs_node_t *to, const char *name) {
    if (!valid_name(old) || !valid_name(name)) return -EINVAL;
    inode_t src, dest, node, victim;
    struct slot orig, target, dotdot;
    bool same = from->internal_id == to->internal_id;
    inode_t *out = same ? &src : &dest;
    read_inode(from->internal_id, g_sb, fs_gdt, &src);
    if (!same) read_inode(to->internal_id, g_sb, fs_gdt, out);
    int ino = locate(&src, old, &orig), other = locate(out, name, &target);
    if (ino <= 0) return ino ? ino : -ENOENT;
    if (other < 0 || other == ino) return other < 0 ? other : 0;
    read_inode(ino, g_sb, fs_gdt, &node);
    if (!mutable(&node)) return -EACCES;
    bool directory = KIND(node) == EXT2_S_IFDIR;
    if (other) {
        read_inode(other, g_sb, fs_gdt, &victim);
        int result = removable(&victim, directory);
        if (result) return result;
    }
    if (directory && !same) {
        if (locate(&node, "..", &dotdot) != (int)from->internal_id) return -EIO;
        /* Reject cycles using inode identities, including aliases via '..'. */
        uint32_t parent = to->internal_id;
        for (unsigned depth = 0; parent != 2; depth++) {
            if (depth >= 128 || parent == (uint32_t)ino) return -EINVAL;
            parent = ext2_lookup(parent, "..");
            if (!parent) return -EIO;
        }
    }
    /* No destructive step until all checks and any allocation have succeeded. */
    uint32_t now = rtc_get_epoch();
    if (other) {
        replace(target, ino);
        drop_link(other, &victim, now);
        if (directory) out->i_links_count--;
    } else if (!insert(out, ino, name, directory)) return -ENOSPC;
    replace(orig, 0);
    if (directory && !same) {
        replace(dotdot, to->internal_id);
        src.i_links_count--;
        out->i_links_count++;
    }
    node.i_ctime = src.i_ctime = src.i_mtime = now;
    out->i_ctime = out->i_mtime = now;
    put_inode(ino, &node);
    put_inode(from->internal_id, &src);
    if (!same) put_inode(to->internal_id, out);
    put_counts();
    return 0;
}

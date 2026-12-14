#include "vfs.h"
#include "mount.h"
#include "debug.h"
#include "memory.h"
#include "string.h"

/* ---------------------------------------------------------------
 * ramfs — a minimal in-memory filesystem prototype.
 *
 * It keeps a flat list of files attached to a single root directory.
 * This is the "雏形" (prototype) target for the mount system: an FS
 * that can be mounted anywhere via `mount /mnt/ram ramfs`.
 * --------------------------------------------------------------- */

#define RAMFS_MAX_FILES 32

typedef struct {
    char     name[VFS_NAME_MAX + 1];
    uint8_t *data;
    uint32_t size;
} ramfs_file_t;

typedef struct {
    vfs_filesystem_t *fs;     /* back-pointer to the instance        */
    vfs_node_t        root;   /* root directory node                 */
    ramfs_file_t      files[RAMFS_MAX_FILES];
    uint32_t          count;
} ramfs_sb_t;

/* ---- instance ops ---- */

static bool ramfs_lookup(vfs_node_t *parent, const char *name, vfs_node_t *out) {
    ramfs_sb_t *sb = (ramfs_sb_t *)parent->fs->private_data;
    if (parent->internal_id != 0) return false; /* only root holds files */

    if (strcmp(name, ".") == 0)  { *out = *parent; return true; }
    if (strcmp(name, "..") == 0) { *out = *parent; return true; }

    for (uint32_t i = 0; i < sb->count; i++) {
        if (strcmp(sb->files[i].name, name) == 0) {
            memset(out, 0, sizeof(*out));
            out->fs = parent->fs;
            out->internal_id = i + 1;
            out->type = VFS_TYPE_FILE;
            out->size = sb->files[i].size;
            out->mode = 0100644;
            strncpy(out->name, name, VFS_NAME_MAX);
            return true;
        }
    }
    return false;
}

static int ramfs_read(vfs_node_t *node, uint32_t off, uint32_t size, uint8_t *buf) {
    ramfs_sb_t *sb = (ramfs_sb_t *)node->fs->private_data;
    if (node->internal_id == 0) return -1;
    uint32_t idx = node->internal_id - 1;
    if (idx >= sb->count) return -1;
    if (off >= sb->files[idx].size) return 0;
    if (size > sb->files[idx].size - off)
        size = sb->files[idx].size - off;
    memcpy(buf, sb->files[idx].data + off, size);
    return (int)size;
}

static bool ramfs_ls(vfs_node_t *node) {
    ramfs_sb_t *sb = (ramfs_sb_t *)node->fs->private_data;
    if (node->internal_id != 0) return false;
    for (uint32_t i = 0; i < sb->count; i++) {
        serial_puts("[ls] ramfs entry=");
        serial_puts(sb->files[i].name);
        serial_puts("\n");
    }
    return true;
}

static vfs_filesystem_ops_t ramfs_ops = {
    .lookup = ramfs_lookup,
    .read   = ramfs_read,
    .ls     = ramfs_ls,
};

/* Public helper: create a file inside a mounted ramfs instance. */
bool ramfs_create(vfs_filesystem_t *fs, const char *name, const char *content) {
    ramfs_sb_t *sb = (ramfs_sb_t *)fs->private_data;
    if (!sb || sb->count >= RAMFS_MAX_FILES) return false;
    uint32_t len = strlen(content);
    uint8_t *buf = kmalloc(len + 1);
    if (!buf) return false;
    memcpy(buf, content, len + 1);
    strncpy(sb->files[sb->count].name, name, VFS_NAME_MAX);
    sb->files[sb->count].data = buf;
    sb->files[sb->count].size = len;
    sb->count++;
    return true;
}

/* ---- driver mount() ---- */

static vfs_fs_type_t g_ramfs_type;

static bool ramfs_mount(vfs_fs_type_t *self, const char *dev,
                        uint32_t flags, vfs_filesystem_t **out_fs,
                        vfs_node_t *out_root) {
    (void)self; (void)dev; (void)flags;
    ramfs_sb_t *sb = kmalloc(sizeof(ramfs_sb_t));
    if (!sb) return false;
    memset(sb, 0, sizeof(*sb));

    vfs_filesystem_t *fs = kmalloc(sizeof(vfs_filesystem_t));
    if (!fs) { kfree(sb); return false; }
    memset(fs, 0, sizeof(*fs));
    fs->name = "ramfs";
    fs->ops = &ramfs_ops;
    fs->private_data = sb;
    sb->fs = fs;

    memset(&sb->root, 0, sizeof(sb->root));
    sb->root.fs = fs;
    sb->root.internal_id = 0;
    sb->root.type = VFS_TYPE_DIR;
    sb->root.mode = 0040755;
    strncpy(sb->root.name, "/", 1);

    /* seed with a couple of demo files */
    ramfs_create(fs, "welcome.txt", "Hello from ramfs! This is a mounted in-memory FS.\n");
    ramfs_create(fs, "note.txt",    "Edit me via ramfs_create().\n");

    *out_fs = fs;
    *out_root = sb->root;
    return true;
}

void ramfs_register(void) {
    g_ramfs_type.name = "ramfs";
    g_ramfs_type.mount = ramfs_mount;
    g_ramfs_type.next = NULL;
    vfs_register_fs_type(&g_ramfs_type);
}

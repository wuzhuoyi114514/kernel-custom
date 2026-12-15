#include "mount.h"
#include "debug.h"
#include "memory.h"
#include "string.h"
#include "vga.h"

/* ---------------------------------------------------------------
 * Filesystem driver registry (linked list of vfs_fs_type_t)
 * --------------------------------------------------------------- */
static vfs_fs_type_t *g_fs_types = NULL;

void vfs_register_fs_type(vfs_fs_type_t *type) {
    if (!type) return;
    type->next = g_fs_types;
    g_fs_types = type;
}

vfs_fs_type_t *vfs_find_fs_type(const char *name) {
    for (vfs_fs_type_t *t = g_fs_types; t; t = t->next) {
        if (strcmp(t->name, name) == 0)
            return t;
    }
    return NULL;
}

/* ---------------------------------------------------------------
 * Mount table
 * --------------------------------------------------------------- */
static mount_entry_t g_mounts[MAX_MOUNTS];

static mount_entry_t *mount_alloc(void) {
    for (int i = 0; i < MAX_MOUNTS; i++) {
        if (!g_mounts[i].used)
            return &g_mounts[i];
    }
    return NULL;
}

/* Find the most-specific (longest) mount whose path is a prefix of `path`.
 * Used by the VFS path walker to transparently cross mount points. */
mount_entry_t *vfs_mount_lookup(const char *path) {
    mount_entry_t *best = NULL;
    uint32_t best_len = 0;

    for (int i = 0; i < MAX_MOUNTS; i++) {
        if (!g_mounts[i].used) continue;
        const char *mp = g_mounts[i].mountpoint;
        uint32_t mplen = strlen(mp);
        if (mplen == 0) continue;

        /* exact match, or prefix match followed by '/' */
        if (strcmp(path, mp) == 0) {
            if (mplen > best_len) { best = &g_mounts[i]; best_len = mplen; }
        } else if (strncmp(path, mp, mplen) == 0 && path[mplen] == '/') {
            if (mplen > best_len) { best = &g_mounts[i]; best_len = mplen; }
        }
    }
    return best;
}

int vfs_mount(const char *mountpoint, const char *fstype,
              const char *source, uint32_t flags) {
    if (!mountpoint || !fstype) return -1;

    /* already mounted here? */
    for (int i = 0; i < MAX_MOUNTS; i++) {
        if (g_mounts[i].used && strcmp(g_mounts[i].mountpoint, mountpoint) == 0) {
            serial_puts("[mount] already mounted at ");
            serial_puts(mountpoint);
            serial_puts("\n");
            return -1;
        }
    }

    vfs_fs_type_t *type = vfs_find_fs_type(fstype);
    if (!type) {
        serial_puts("[mount] unknown filesystem type: ");
        serial_puts(fstype);
        serial_puts("\n");
        return -1;
    }

    mount_entry_t *m = mount_alloc();
    if (!m) {
        serial_puts("[mount] mount table full\n");
        return -1;
    }

    vfs_filesystem_t *fs = NULL;
    vfs_node_t root;
    if (!type->mount(type, source, flags, &fs, &root)) {
        serial_puts("[mount] driver mount() failed for: ");
        serial_puts(fstype);
        serial_puts("\n");
        return -1;
    }

    memset(m, 0, sizeof(*m));
    if (source) strncpy(m->source, source, sizeof(m->source) - 1);
    strncpy(m->mountpoint, mountpoint, sizeof(m->mountpoint) - 1);
    m->type = type;
    m->fs   = fs;
    m->root = root;
    m->flags = flags;
    m->used = true;

    serial_puts("[mount] mounted ");
    serial_puts(fstype);
    serial_puts(" on ");
    serial_puts(mountpoint);
    serial_puts("\n");
    return 0;
}

bool vfs_umount(const char *mountpoint) {
    for (int i = 0; i < MAX_MOUNTS; i++) {
        if (g_mounts[i].used && strcmp(g_mounts[i].mountpoint, mountpoint) == 0) {
            g_mounts[i].used = false;
            serial_puts("[mount] unmounted ");
            serial_puts(mountpoint);
            serial_puts("\n");
            return true;
        }
    }
    return false;
}

void vfs_list_mounts(void) {
    serial_puts("[mount] --- mount table ---\n");
    for (int i = 0; i < MAX_MOUNTS; i++) {
        if (!g_mounts[i].used) continue;
        serial_puts("[mount] ");
        serial_puts(g_mounts[i].mountpoint);
        serial_puts("  type=");
        serial_puts(g_mounts[i].type->name);
        serial_puts("\n");

        vga_puts(g_mounts[i].mountpoint);
        vga_puts("  type=");
        vga_puts(g_mounts[i].type->name);
        vga_puts("\n");
    }
}

uint32_t vfs_mount_count(void) {
    return MAX_MOUNTS;
}

const mount_entry_t *vfs_mount_get(uint32_t idx) {
    if (idx >= MAX_MOUNTS) return NULL;
    return &g_mounts[idx];
}

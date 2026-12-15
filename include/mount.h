#ifndef MOUNT_H
#define MOUNT_H

#include <stdint.h>
#include <stdbool.h>
#include "vfs.h"

/* Forward declaration of the filesystem driver ("file_system_type" in Linux) */
struct vfs_fs_type;

/*
 * A mounted instance. Corresponds to a superblock + root in Linux.
 * `root` is the vfs_node describing the root of this filesystem.
 */
typedef struct mount_entry {
    char source[32];              /* device or backing store for /proc/mounts */
    char             mountpoint[VFS_NAME_MAX + 64]; /* absolute path, e.g. /mnt/ram */
    struct vfs_fs_type *type;                       /* driver that created it      */
    vfs_filesystem_t *fs;                           /* filesystem instance         */
    vfs_node_t        root;                         /* cached root node            */
    uint32_t          flags;                        /* e.g. MS_RDONLY              */
    bool              used;
} mount_entry_t;

/*
 * Filesystem driver. Register one per on-disk/virtual filesystem kind
 * (ext2, mockfs, ramfs, ...). The ->mount() callback builds a
 * vfs_filesystem_t instance and returns its root node via out_root.
 */
typedef struct vfs_fs_type {
    const char *name;                 /* "ext2", "ramfs", "mockfs"          */
    bool (*mount)(struct vfs_fs_type *self,
                  const char *dev,    /* source device/string (may be NULL) */
                  uint32_t flags,
                  vfs_filesystem_t **out_fs,
                  vfs_node_t *out_root);
    struct vfs_fs_type *next;         /* registry linked list               */
} vfs_fs_type_t;

/* flags */
#define MS_RDONLY  0x0001
#define MS_NOEXEC  0x0002

#define MAX_MOUNTS 16

/* Registration of filesystem drivers */
void vfs_register_fs_type(vfs_fs_type_t *type);
vfs_fs_type_t *vfs_find_fs_type(const char *name);

/* Mount table management */
int  vfs_mount(const char *mountpoint, const char *fstype,
               const char *source, uint32_t flags);
bool vfs_umount(const char *mountpoint);
void vfs_list_mounts(void);

/* Resolve a path prefix to a mount entry (used by vfs_resolve_path) */
mount_entry_t *vfs_mount_lookup(const char *path);

/* Iterate the mount table (idx from 0..vfs_mount_count()-1) */
uint32_t vfs_mount_count(void);
const mount_entry_t *vfs_mount_get(uint32_t idx);

/* Initialize the built-in filesystem drivers */
void fs_types_init(void);

/* ramfs driver self-registration (defined in ramfs.c) */
void ramfs_register(void);

#endif

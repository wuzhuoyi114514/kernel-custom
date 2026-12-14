#ifndef VDIR_H
#define VDIR_H

#include <stdint.h>
#include <stdbool.h>
#include "vfs.h"

/* Virtual (auto-created) directory filesystem.
 * When a mountpoint such as /mnt/ram is requested but its parent
 * directory (/mnt) does not exist in the underlying filesystem, the
 * kernel creates lightweight synthetic directories so that the path
 * resolves and `ls`/`cd` work without touching the on-disk FS. */

extern vfs_filesystem_t g_vdir_fs;

/* Register a virtual directory (and all its parent components). */
void vfs_vdir_register(const char *path);

/* Resolve an absolute path to a virtual-directory node, if registered. */
bool vfs_vdir_resolve(const char *abs_path, vfs_node_t *out);

/* Print virtual directories that are direct children of `prefix`. */
void vfs_vdir_list(const char *prefix);

#endif

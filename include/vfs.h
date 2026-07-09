#ifndef VFS_H
#define VFS_H

#include <stdint.h>
#include <stdbool.h>

#define VFS_TYPE_FILE 1
#define VFS_TYPE_DIR  2

#define VFS_NAME_MAX 31

struct vfs_filesystem;

typedef struct vfs_node {
    struct vfs_filesystem *fs;
    uint32_t internal_id;
    uint32_t size;
    uint32_t type;
    char name[VFS_NAME_MAX + 1];
    uint16_t mode;
    uint32_t uid;
    uint32_t gid;
    uint64_t atime;
    uint64_t mtime;
    uint64_t ctime;
} vfs_node_t;

typedef struct vfs_filesystem_ops {
    bool (*lookup)(vfs_node_t *parent, const char *name, vfs_node_t *out_node);
    bool (*read)(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer);
    bool (*ls)(vfs_node_t *node);
} vfs_filesystem_ops_t;

typedef struct vfs_filesystem {
    const char *name;
    vfs_filesystem_ops_t *ops;
    void *private_data;
} vfs_filesystem_t;

extern vfs_node_t g_root_node;
extern vfs_node_t g_cwd_node;
extern vfs_node_t g_mock_fs_root;

void vfs_init(void);
bool vfs_resolve_path(const char *path, vfs_node_t *out_node);
bool vfs_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer);
bool vfs_ls(vfs_node_t *node);
bool vfs_cd(const char *path);
bool vfs_cat(const char *path);

#endif

#ifndef VFS_H
#define VFS_H

#include <stdint.h>
#include <stdbool.h>
#include <dirent.h>

#define VFS_TYPE_FILE 1
#define VFS_TYPE_DIR  2
#define VFS_TYPE_CHAR 3

#ifdef AG_NATIVE64
#define VFS_NAME_MAX 127
#else
#define VFS_NAME_MAX 31
#endif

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
    int (*read)(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer);
    int (*write)(vfs_node_t *node, uint32_t offset, uint32_t size, const uint8_t *buffer);
    bool (*create)(vfs_node_t *parent, const char *name, vfs_node_t *out_node);
    bool (*mkdir)(vfs_node_t *parent, const char *name, vfs_node_t *out_node);
    bool (*truncate)(vfs_node_t *node);
    bool (*touch)(uint32_t id);
    int (*remove)(vfs_node_t *parent, const char *name, bool directory);
    int (*rename)(vfs_node_t *from, const char *old, vfs_node_t *to, const char *name);
    bool (*ls)(vfs_node_t *node);
    bool (*readdir)(vfs_node_t *node, uint32_t *cookie, struct dirent *out);
    /* Optional immutable contents for one open file description. Return 0
     * on success; the caller owns the kmalloc'd data until the final close. */
    int (*snapshot)(vfs_node_t *node, uint8_t **data, uint32_t *size);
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
int vfs_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer);
int vfs_write(vfs_node_t *node, uint32_t offset, uint32_t size, const uint8_t *buffer);
bool vfs_create(vfs_node_t *parent, const char *name, vfs_node_t *out_node);
bool vfs_mkdir(vfs_node_t *parent, const char *name, vfs_node_t *out_node);
bool vfs_truncate(vfs_node_t *node);
bool vfs_ls(vfs_node_t *node);
bool vfs_cd(const char *path);
bool vfs_update_cwd_path(char *cwd, const char *path);
bool vfs_cat(const char *path);
bool vfs_readdir(vfs_node_t *node, uint32_t *cookie, struct dirent *out);

#endif

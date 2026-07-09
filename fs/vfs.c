#include "vfs.h"
#include "ext2.h"
#include "fs_runtime.h"
#include "mount.h"
#include "vga.h"
#include "debug.h"
#include "memory.h"
#include "string.h"
#include "shell_state.h"

// Define filesystems
vfs_filesystem_t g_ext2_fs;
vfs_filesystem_t g_mock_fs;

vfs_node_t g_root_node;
vfs_node_t g_cwd_node;
vfs_node_t g_mock_fs_root;

/* ---- filesystem driver wrappers (vfs_fs_type_t) ----
 * ext2 / mockfs are set up once in vfs_init(); their mount() callback
 * simply returns the already-built instance. ramfs registers itself
 * in ramfs_register() (see ramfs.c). */

static vfs_fs_type_t g_ext2_type;
static vfs_fs_type_t g_mock_type;

static bool ext2_type_mount(vfs_fs_type_t *self, const char *dev,
                            uint32_t flags, vfs_filesystem_t **out_fs,
                            vfs_node_t *out_root) {
    if (g_ext2_fs.ops == NULL) return false; /* not initialized */
    *out_fs = &g_ext2_fs;
    *out_root = g_root_node;
    return true;
}

static bool mock_type_mount(vfs_fs_type_t *self, const char *dev,
                            uint32_t flags, vfs_filesystem_t **out_fs,
                            vfs_node_t *out_root) {
    *out_fs = &g_mock_fs;
    *out_root = g_mock_fs_root;
    return true;
}

static void vfs_clear_node(vfs_node_t *node) {
    memset(node, 0, sizeof(vfs_node_t));
}

static bool vfs_copy_name(char *dest, const char *name) {
    uint32_t i = 0;

    if (!dest || !name) {
        return false;
    }

    while (name[i] != '\0') {
        if (i >= VFS_NAME_MAX) {
            dest[0] = '\0';
            return false;
        }
        dest[i] = name[i];
        i++;
    }

    dest[i] = '\0';
    return true;
}

static bool vfs_name_is_valid(const char *name) {
    uint32_t len = 0;

    if (!name) {
        return false;
    }

    while (name[len] != '\0') {
        if (len >= VFS_NAME_MAX) {
            return false;
        }
        len++;
    }

    return true;
}

static void vfs_fill_ext2_node(vfs_node_t *node,
                               vfs_filesystem_t *fs,
                               uint32_t inode_num,
                               const char *name,
                               struct ext2_inode *inode) {
    vfs_clear_node(node);
    node->fs = fs;
    node->internal_id = inode_num;
    node->size = inode->i_size;
    node->type = ((inode->i_mode & 0xF000) == 0x4000) ? VFS_TYPE_DIR : VFS_TYPE_FILE;
    node->mode = inode->i_mode;
    node->uid = inode->i_uid;
    node->gid = inode->i_gid;
    node->atime = inode->i_atime;
    node->mtime = inode->i_mtime;
    node->ctime = inode->i_ctime;
    vfs_copy_name(node->name, name);
}

static void vfs_fill_mock_node(vfs_node_t *node,
                               vfs_filesystem_t *fs,
                               uint32_t internal_id,
                               uint32_t type,
                               uint32_t size,
                               const char *name) {
    vfs_clear_node(node);
    node->fs = fs;
    node->internal_id = internal_id;
    node->type = type;
    node->size = size;
    node->mode = (type == VFS_TYPE_DIR) ? 0040755 : 0100644;
    node->uid = 0;
    node->gid = 0;
    vfs_copy_name(node->name, name);
}

// ==========================================
// Ext2 VFS Operations
// ==========================================

extern uint32_t ext2_lookup(uint32_t dir_inode_num, const char *name);
extern void ext2_ls(uint32_t dir_inode_num);

static bool ext2_vfs_lookup(vfs_node_t *parent, const char *name, vfs_node_t *out_node) {
    if (parent->type != VFS_TYPE_DIR) return false;
    if (!vfs_name_is_valid(name)) return false;

    uint32_t ino = ext2_lookup(parent->internal_id, name);
    if (ino == 0) return false;

    struct ext2_inode inode;
    read_inode(ino, g_sb, fs_gdt, &inode);
    vfs_fill_ext2_node(out_node, parent->fs, ino, name, &inode);

    return true;
}

static bool ext2_vfs_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    struct ext2_inode inode;
    read_inode(node->internal_id, g_sb, fs_gdt, &inode);

    if (offset >= inode.i_size) return false;
    if (offset + size > inode.i_size) {
        size = inode.i_size - offset;
    }

    uint32_t block_size = g_block_size;
    uint8_t *temp_block = kmalloc(block_size);
    if (!temp_block) return false;

    uint32_t bytes_read = 0;
    while (bytes_read < size) {
        uint32_t file_pos = offset + bytes_read;
        uint32_t block_index = file_pos / block_size;
        uint32_t block_offset = file_pos % block_size;
        uint32_t bytes_to_copy = block_size - block_offset;
        if (bytes_to_copy > (size - bytes_read)) {
            bytes_to_copy = size - bytes_read;
        }

        // Resolve block_index to physical block_id
        uint32_t block_id = 0;
        if (block_index < 12) {
            block_id = inode.i_block[block_index];
        } else {
            // Single indirect block
            uint32_t indirect_block_id = inode.i_block[12];
            if (indirect_block_id != 0) {
                uint8_t *indirect_buf = kmalloc(block_size);
                if (indirect_buf) {
                    read_fs_block(indirect_block_id, indirect_buf);
                    uint32_t *entries = (uint32_t *)indirect_buf;
                    uint32_t entry_index = block_index - 12;
                    if (entry_index < block_size / 4) {
                        block_id = entries[entry_index];
                    }
                    kfree(indirect_buf);
                }
            }
        }

        if (block_id == 0) {
            memset(buffer + bytes_read, 0, bytes_to_copy);
        } else {
            read_fs_block(block_id, temp_block);
            memcpy(buffer + bytes_read, temp_block + block_offset, bytes_to_copy);
        }

        bytes_read += bytes_to_copy;
    }

    kfree(temp_block);
    return true;
}

static bool ext2_vfs_ls(vfs_node_t *node) {
    if (node->type != VFS_TYPE_DIR) return false;
    ext2_ls(node->internal_id);
    return true;
}

// ==========================================
// MockFS (Memory-based Read-Only FS)
// ==========================================

typedef struct {
    const char *name;
    const char *content;
    uint32_t size;
} mock_file_t;

static mock_file_t mock_files[] = {
    { "README.txt", "Welcome to Antigravity OS! Multiple FS support is active.\n", sizeof("Welcome to Antigravity OS! Multiple FS support is active.\n") - 1 },
    { "hello.txt", "Hello from the second filesystem!\n", sizeof("Hello from the second filesystem!\n") - 1 }
};
#define MOCK_FILES_COUNT (sizeof(mock_files) / sizeof(mock_files[0]))

static bool mock_vfs_lookup(vfs_node_t *parent, const char *name, vfs_node_t *out_node) {
    if (parent->type != VFS_TYPE_DIR || parent->internal_id != 0) return false;
    if (!vfs_name_is_valid(name)) return false;

    if (strcmp(name, ".") == 0) {
        *out_node = *parent;
        return true;
    }

    if (strcmp(name, "..") == 0) {
        *out_node = g_root_node;
        return true;
    }

    for (uint32_t i = 0; i < MOCK_FILES_COUNT; i++) {
        if (strcmp(mock_files[i].name, name) == 0) {
            vfs_fill_mock_node(out_node,
                               parent->fs,
                               i + 1,
                               VFS_TYPE_FILE,
                               mock_files[i].size,
                               mock_files[i].name);
            return true;
        }
    }
    return false;
}

static bool mock_vfs_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    if (node->type != VFS_TYPE_FILE || node->internal_id == 0) return false;

    uint32_t idx = node->internal_id - 1;
    if (idx >= MOCK_FILES_COUNT) return false;

    if (offset >= mock_files[idx].size) return false;
    if (offset + size > mock_files[idx].size) {
        size = mock_files[idx].size - offset;
    }

    memcpy(buffer, mock_files[idx].content + offset, size);
    return true;
}

static bool mock_vfs_ls(vfs_node_t *node) {
    if (node->type != VFS_TYPE_DIR || node->internal_id != 0) return false;

    for (uint32_t i = 0; i < MOCK_FILES_COUNT; i++) {
        vga_puts("      ");
        vga_puts(mock_files[i].name);
        vga_puts("\n");
        
        serial_puts("[ls] mock entry=");
        serial_puts(mock_files[i].name);
        serial_puts("\n");
    }
    return true;
}

// ==========================================
// VFS Core Functions
// ==========================================

static vfs_filesystem_ops_t ext2_ops = {
    .lookup = ext2_vfs_lookup,
    .read = ext2_vfs_read,
    .ls = ext2_vfs_ls
};

static vfs_filesystem_ops_t mock_ops = {
    .lookup = mock_vfs_lookup,
    .read = mock_vfs_read,
    .ls = mock_vfs_ls
};

void vfs_init(void) {
    g_ext2_fs.name = "ext2";
    g_ext2_fs.ops = &ext2_ops;
    g_ext2_fs.private_data = NULL;

    g_mock_fs.name = "mockfs";
    g_mock_fs.ops = &mock_ops;
    g_mock_fs.private_data = NULL;

    // MockFS root node
    vfs_fill_mock_node(&g_mock_fs_root, &g_mock_fs, 0, VFS_TYPE_DIR, 0, "mock");

    /* Register filesystem drivers */
    g_ext2_type.name = "ext2";
    g_ext2_type.mount = ext2_type_mount;
    vfs_register_fs_type(&g_ext2_type);

    g_mock_type.name = "mockfs";
    g_mock_type.mount = mock_type_mount;
    vfs_register_fs_type(&g_mock_type);

    ramfs_register();

    if (g_sb != NULL) {
        // Ext2 root is inode 2
        struct ext2_inode root_ino;
        read_inode(2, g_sb, fs_gdt, &root_ino);
        vfs_fill_ext2_node(&g_root_node, &g_ext2_fs, 2, "/", &root_ino);
        vfs_mount("/", "ext2", NULL, MS_RDONLY);
    } else {
        // No on-disk filesystem: use a ramfs as the root so the
        // kernel shell still has a working "/" to operate on.
        serial_puts("[vfs] no ext2 found, using ramfs as root /\n");
        vfs_mount("/", "ramfs", NULL, 0);
    }

    /* Make "/" resolve to whichever filesystem was mounted there */
    mount_entry_t *root_mnt = vfs_mount_lookup("/");
    if (root_mnt) {
        g_root_node = root_mnt->root;
    }
    g_cwd_node = g_root_node;

    vfs_mount("/mock", "mockfs", NULL, 0);
}

static void vfs_path_pop(char *path_buf);
static bool vfs_path_push(char *path_buf, const char *name);

bool vfs_resolve_path(const char *path, vfs_node_t *out_node) {
    if (path == NULL || *path == '\0') return false;

    vfs_node_t current_node;
    char abs_path[SHELL_CWD_PATH_MAX];
    if (path[0] == '/') {
        current_node = g_root_node;
        abs_path[0] = '/';
        abs_path[1] = '\0';
        path++;
    } else {
        current_node = g_cwd_node;
        strncpy(abs_path, g_cwd_path, sizeof(abs_path) - 1);
        abs_path[sizeof(abs_path) - 1] = '\0';
    }

    if (*path == '\0') {
        *out_node = current_node;
        return true;
    }

    char name[VFS_NAME_MAX + 1];
    while (*path != '\0') {
        int i = 0;
        while (*path != '/' && *path != '\0') {
            if (i >= VFS_NAME_MAX) {
                return false;
            }
            name[i++] = *path++;
        }
        name[i] = '\0';
        if (*path == '/') path++;

        if (name[0] == '\0') continue;
        if (strcmp(name, ".") == 0) continue;

        /* Build the candidate absolute path for this component */
        char candidate[SHELL_CWD_PATH_MAX];
        if (strcmp(abs_path, "/") == 0) {
            candidate[0] = '/'; candidate[1] = '\0';
            strncat(candidate, name, sizeof(candidate) - 2);
        } else {
            strncpy(candidate, abs_path, sizeof(candidate) - 1);
            candidate[sizeof(candidate) - 1] = '\0';
            strncat(candidate, "/", sizeof(candidate) - strlen(candidate) - 1);
            strncat(candidate, name, sizeof(candidate) - strlen(candidate) - 1);
        }

        /* If this exact path is a mount point, cross into it without
         * requiring the parent filesystem to contain the entry. */
        mount_entry_t *me = vfs_mount_lookup(candidate);
        if (me && strcmp(me->mountpoint, candidate) == 0) {
            current_node = me->root;
            strncpy(abs_path, candidate, sizeof(abs_path) - 1);
            abs_path[sizeof(abs_path) - 1] = '\0';
            continue;
        }

        /* ".." at a mount root: cross back to the parent FS */
        if (strcmp(name, "..") == 0) {
            mount_entry_t *cur = vfs_mount_lookup(abs_path);
            if (cur && strcmp(cur->mountpoint, abs_path) == 0) {
                vfs_path_pop(abs_path);
                if (!vfs_resolve_path(abs_path, &current_node))
                    current_node = g_root_node;
                continue;
            }
        }

        vfs_node_t next_node;
        if (!current_node.fs->ops->lookup(&current_node, name, &next_node)) {
            return false;
        }
        current_node = next_node;

        /* Update absolute path and transparently cross into a mount */
        strncpy(abs_path, candidate, sizeof(abs_path) - 1);
        abs_path[sizeof(abs_path) - 1] = '\0';
        me = vfs_mount_lookup(abs_path);
        if (me && strcmp(me->mountpoint, abs_path) == 0) {
            current_node = me->root;
        }
    }

    *out_node = current_node;
    return true;
}

static void vfs_path_pop(char *path_buf) {
    int len = strlen(path_buf);
    int last_slash = -1;

    if (len <= 1) {
        path_buf[0] = '/';
        path_buf[1] = '\0';
        return;
    }

    for (int i = 0; i < len; i++) {
        if (path_buf[i] == '/') {
            last_slash = i;
        }
    }

    if (last_slash <= 0) {
        path_buf[0] = '/';
        path_buf[1] = '\0';
    } else {
        path_buf[last_slash] = '\0';
    }
}

static bool vfs_path_push(char *path_buf, const char *name) {
    int len = strlen(path_buf);
    int name_len = strlen(name);

    if (name_len == 0 || !vfs_name_is_valid(name)) {
        return true;
    }

    if (len == 1 && path_buf[0] == '/') {
        if (1 + name_len >= SHELL_CWD_PATH_MAX) {
            return false;
        }
        strcpy(path_buf + 1, name);
        return true;
    }

    if (len + 1 + name_len >= SHELL_CWD_PATH_MAX) {
        return false;
    }

    path_buf[len] = '/';
    strcpy(path_buf + len + 1, name);
    return true;
}

static bool vfs_update_cwd_path(const char *path) {
    char new_path[SHELL_CWD_PATH_MAX];

    if (!path || *path == '\0') {
        return false;
    }

    if (path[0] == '/') {
        new_path[0] = '/';
        new_path[1] = '\0';
        path++;
    } else {
        strcpy(new_path, g_cwd_path);
    }

    char name[VFS_NAME_MAX + 1];
    while (*path != '\0') {
        int i = 0;
        while (*path != '/' && *path != '\0') {
            if (i >= VFS_NAME_MAX) {
                return false;
            }
            name[i++] = *path++;
        }
        name[i] = '\0';
        if (*path == '/') path++;

        if (name[0] == '\0' || strcmp(name, ".") == 0) {
            continue;
        }

        if (strcmp(name, "..") == 0) {
            vfs_path_pop(new_path);
            continue;
        }

        if (!vfs_path_push(new_path, name)) {
            return false;
        }
    }

    strcpy(g_cwd_path, new_path);
    return true;
}

bool vfs_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    if (!node || !node->fs || !node->fs->ops->read) return false;
    return node->fs->ops->read(node, offset, size, buffer);
}

bool vfs_ls(vfs_node_t *node) {
    if (!node || !node->fs || !node->fs->ops->ls) return false;
    bool ret = node->fs->ops->ls(node);

    /* Show child mount points living directly under this directory */
    char prefix[SHELL_CWD_PATH_MAX];
    strncpy(prefix, g_cwd_path, sizeof(prefix) - 1);
    prefix[sizeof(prefix) - 1] = '\0';
    uint32_t plen = strlen(prefix);
    if (plen == 0) { prefix[0] = '/'; prefix[1] = '\0'; plen = 1; }

    uint32_t n = vfs_mount_count();
    for (uint32_t i = 0; i < n; i++) {
        const mount_entry_t *me = vfs_mount_get(i);
        if (!me || !me->used) continue;
        const char *mp = me->mountpoint;
        uint32_t mplen = strlen(mp);
        /* child of current dir: prefix matches and exactly one extra segment */
        if (strncmp(mp, prefix, plen) == 0 && mp[plen] == '/' &&
            strchr(mp + plen + 1, '/') == NULL) {
            vga_puts("<DIR> ");
            vga_puts(mp + plen + 1);
            vga_puts("\n");
            serial_puts("[ls] mount entry=");
            serial_puts(mp + plen + 1);
            serial_puts("\n");
        }
    }
    return ret;
}

bool vfs_cd(const char *path) {
    vfs_node_t target;
    if (!vfs_resolve_path(path, &target)) {
        vga_puts("cd: No such directory.\n");
        return false;
    }

    if (target.type != VFS_TYPE_DIR) {
        vga_puts("cd: Not a directory.\n");
        return false;
    }

    if (!vfs_update_cwd_path(path)) {
        vga_puts("cd: Path too long.\n");
        return false;
    }

    g_cwd_node = target;

    serial_puts("[cd] cwd_path=");
    serial_puts(g_cwd_path);
    serial_puts("\n");
    return true;
}

bool vfs_cat(const char *path) {
    vfs_node_t file_node;
    if (!vfs_resolve_path(path, &file_node)) {
        vga_puts("cat: File not found.\n");
        return false;
    }

    if (file_node.type != VFS_TYPE_FILE) {
        vga_puts("cat: Cannot cat a directory or special entry.\n");
        return false;
    }

    uint8_t *buf = kmalloc(file_node.size + 1);
    if (!buf) {
        vga_puts("cat: Out of memory.\n");
        return false;
    }

    if (!vfs_read(&file_node, 0, file_node.size, buf)) {
        vga_puts("cat: Read error.\n");
        kfree(buf);
        return false;
    }

    buf[file_node.size] = '\0';
    vga_puts((const char *)buf);
    vga_puts("\n");

    kfree(buf);
    return true;
}

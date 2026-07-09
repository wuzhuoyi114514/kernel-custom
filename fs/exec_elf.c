#include <stdint.h>
#include <stdbool.h>
#include "../include/ext2.h"
#include "../include/memory.h"
#include "../include/debug.h"
#include "../include/string.h"
#include "../include/fs_runtime.h"
#include "../include/vfs.h"

extern vfs_filesystem_t g_ext2_fs;
extern bool load_elf_program_from_vfs(vfs_node_t *node, uint32_t *page_directory, uint32_t *entry_point_out);
extern void read_inode(uint32_t inode_num, struct ext2_superblock *sb, struct ext2_group_desc *gdt, struct ext2_inode *out_inode);

bool load_elf_program_from_inode(uint32_t inode_num, uint32_t *page_directory, uint32_t *entry_point_out) {
    if (entry_point_out == 0 || page_directory == 0 || inode_num == 0) {
        return false;
    }

    struct ext2_inode inode;
    read_inode(inode_num, g_sb, fs_gdt, &inode);

    if ((inode.i_mode & 0xF000) != 0x8000) {
        dbg_msg("exec", "inode is not a regular file");
        return false;
    }

    if (inode.i_size == 0) {
        dbg_msg("exec", "file is empty");
        return false;
    }

    vfs_node_t node;
    node.fs = &g_ext2_fs;
    node.internal_id = inode_num;
    node.size = inode.i_size;
    node.type = 1;

    return load_elf_program_from_vfs(&node, page_directory, entry_point_out);
}

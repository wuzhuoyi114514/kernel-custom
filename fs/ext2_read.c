#include "ext2.h"
#include "fs_runtime.h"
#include "memory.h"

int ext2_vfs_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    struct ext2_inode inode;
    read_inode(node->internal_id, g_sb, fs_gdt, &inode);

    if (offset >= inode.i_size) return 0;
    if (size > inode.i_size - offset) {
        size = inode.i_size - offset;
    }

    uint32_t block_size = g_block_size;
    uint8_t *temp_block = kmalloc(block_size);
    if (!temp_block) return -1;

    uint32_t bytes_read = 0;
    while (bytes_read < size) {
        uint32_t file_pos = offset + bytes_read;
        uint32_t block_index = file_pos / block_size;
        uint32_t block_offset = file_pos % block_size;
        uint32_t bytes_to_copy = block_size - block_offset;
        if (bytes_to_copy > (size - bytes_read)) {
            bytes_to_copy = size - bytes_read;
        }

        /* The same scratch block can hold each level of indirection before
         * it is overwritten with data. Preserve zero pointers as sparse holes. */
        uint32_t block_id = 0;
        if (block_index < 12) {
            block_id = inode.i_block[block_index];
        } else {
            uint32_t count = block_size / 4, index = block_index - 12;
            uint32_t table = inode.i_block[12];
            if (index >= count) {
                index -= count;
                table = inode.i_block[13];
                /* Large read-only libraries (e.g. LLVM) use triple indirection.
                 * The writer still rejects mutations of these inodes. */
                if (index / count >= count) {
                    index -= count * count;
                    table = inode.i_block[14];
                    if (table) {
                        read_fs_block(table, temp_block);
                        table = ((uint32_t *)temp_block)[index / (count * count)];
                    }
                    index %= count * count;
                }
                if (table) {
                    read_fs_block(table, temp_block);
                    table = ((uint32_t *)temp_block)[index / count];
                }
                index %= count;
            }
            if (table) {
                read_fs_block(table, temp_block);
                block_id = ((uint32_t *)temp_block)[index];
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
    return (int)size;
}

bool ext2_vfs_readdir(vfs_node_t *node, uint32_t *cookie, struct dirent *out) {
    if (!node || !g_sb || !fs_gdt) return false;
    if (node->type != VFS_TYPE_DIR) return false;

    struct ext2_inode dir_inode;
    read_inode(node->internal_id, g_sb, fs_gdt, &dir_inode);

    uint32_t block_size = g_block_size;
    uint8_t *block = kmalloc(block_size);
    if (!block) return false;

    for (uint32_t i = *cookie / block_size; i < 12 && dir_inode.i_block[i]; i++) {
        read_fs_block(dir_inode.i_block[i], block);
        uint32_t offset = *cookie % block_size;

        while (offset + sizeof(struct ext2_dir_entry_2) <= block_size) {
            struct ext2_dir_entry_2 *de = (struct ext2_dir_entry_2 *)(block + offset);
            if (de->rec_len < sizeof(*de) + de->name_len || de->rec_len > block_size - offset) {
                kfree(block);
                return false;
            }
            offset += de->rec_len;
            *cookie = i * block_size + offset;

            if (de->inode) {
                out->d_ino = de->inode;
                out->d_off = *cookie;
                out->d_reclen = sizeof(struct dirent);
                out->d_type = de->file_type;
                uint32_t name_len = de->name_len < sizeof(out->d_name) - 1 ? de->name_len : sizeof(out->d_name) - 1;
                for (uint32_t j = 0; j < name_len; j++) out->d_name[j] = de->name[j];
                out->d_name[name_len] = '\0';
                kfree(block);
                return true;
            }
        }
        *cookie = (i + 1) * block_size;
    }

    kfree(block);
    return false;
}

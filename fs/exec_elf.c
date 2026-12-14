#include <stdint.h>
#include <stdbool.h>
#include "../include/ext2.h"
#include "../include/memory.h"
#include "../include/debug.h"
#include "../include/string.h"
#include "../include/fs_runtime.h"
#include "../include/vfs.h"
#include "errno.h"
#include "shell_api.h"
#include "../src/kernel/task.h"

extern vfs_filesystem_t g_ext2_fs;
extern void read_inode(uint32_t inode_num, struct ext2_superblock *sb, struct ext2_group_desc *gdt, struct ext2_inode *out_inode);

bool load_elf_program_from_inode(uint32_t inode_num, uint32_t *page_directory, struct elf_image *image) {
    if (!image || !page_directory || !inode_num) {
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

    vfs_node_t node = {0};
    node.fs = &g_ext2_fs;
    node.internal_id = inode_num;
    node.size = inode.i_size;
    node.type = VFS_TYPE_FILE;

    return load_elf_program_from_vfs(&node, page_directory, image);
}

/* Copy through the low identity map while the old process (including its
 * argv and envp) is still current. The two stacks need not share an ABI. */
static bool stack_copy(uint32_t *pd, uint32_t dest, const void *data, uint32_t size) {
    const uint8_t *src = data;
    while (size) {
        uint32_t chunk = 4096 - (dest & 4095);
        if (chunk > size) chunk = size;
        uint32_t phys = page_get_phys(pd, dest);
        if (!phys) return false;
        memcpy((void *)phys, src, chunk);
        dest += chunk;
        src += chunk;
        size -= chunk;
    }
    return true;
}

enum { MAX_STRINGS = 64, MAX_STRING_BYTES = 8192 };

static int stack_strings(uint32_t *pd, uint32_t *top, uint32_t floor, uint32_t *ptrs,
                         char *const list[], bool user_args) {
    if (!list) return 0;
    for (unsigned i = 0; ; i++) {
        if (user_args && !paging_user_buffer(current_task->page_directory,
                                             (uint32_t)&list[i], sizeof(*list), false))
            return -EFAULT;
        const char *s = list[i];
        if (!s) return (int)i;
        if (i == MAX_STRINGS) return -E2BIG;
        int len = user_args ? paging_user_strlen(current_task->page_directory, s, MAX_STRING_BYTES)
                            : strlen(s);
        if (len < 0) return len;
        if ((unsigned)len + 1 > *top - floor) return -E2BIG;
        *top -= len + 1;
        if (!stack_copy(pd, *top, s, len + 1)) return -EFAULT;
        ptrs[i] = *top;
    }
}

/* Startup canaries only. Without RDRAND the timing fallback is weak and
 * must not be exposed as a source of cryptographic random bytes. */
static void startup_seed(uint32_t seed[4]) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1));
    for (int i = 0; i < 4; i++) {
        unsigned char ready = 0;
        if (c & (1u << 30)) {
            for (int tries = 0; tries < 10 && !ready; tries++)
                __asm__ volatile("rdrand %0; setc %1" : "=r"(seed[i]), "=qm"(ready));
        }
        if (!ready) {
            uint32_t lo = 0, hi = 0;
            if (d & (1u << 4)) __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
            seed[i] = lo ^ hi;
        }
    }
}

int elf_build_stack(uint32_t *pd, const struct elf_image *image, const char *path,
                    char *const argv[], char *const envp[], bool user_args, uint32_t *sp) {
    uint32_t top = image->linux_abi ? LINUX_LIMIT : USER_STACK_TOP;
    uint32_t base = top - (image->linux_abi ? LINUX_STACK_SIZE : USER_STACK_SIZE);
    if (image->linux_abi) {
        if (!paging_linux_alloc(pd, base, top, true)) return -ENOMEM;
    } else if (!alloc_user_stack(pd, top)) return -ENOMEM;

    /* Reserve one page below the initial frame for startup code. */
    uint32_t floor = base + 4096;
    uint32_t words[3 + MAX_STRINGS * 2] = {0};
    int argc = stack_strings(pd, &top, floor, words + 1, argv, user_args);
    if (argc < 0) return argc;
    if (image->linux_abi && !argc) {
        words[1] = --top;  /* empty argv[0] on the zeroed stack */
        argc = 1;
    }
    words[0] = argc;
    int envc = stack_strings(pd, &top, floor, words + argc + 2, envp, user_args);
    if (envc < 0) return envc;
    uint32_t bytes = (argc + envc + 3) * sizeof(uint32_t);
    if (image->linux_abi) {
        uint32_t seed[4];
        startup_seed(seed);
        uint32_t path_bytes = strlen(path) + 1;
        uint32_t filename = top - path_bytes;
        uint32_t random = (filename - sizeof(seed)) & ~15u;
        const uint32_t auxv[] = {
            3, image->phdr, 4, sizeof(struct elf32_phdr), 5, image->phnum,
            6, 4096, 7, image->interp_base, 8, 0, 9, image->program_entry,
            11, 0, 12, 0, 13, 0, 14, 0,             /* UID, EUID, GID, EGID */
            17, 100, 23, 0, 25, random, 31, filename, 0, 0
        };
        top = (random - sizeof(auxv) - bytes) & ~15u;
        if (top < floor) return -E2BIG;
        if (!stack_copy(pd, filename, path, path_bytes) ||
            !stack_copy(pd, random, seed, sizeof(seed)) ||
            !stack_copy(pd, top + bytes, auxv, sizeof(auxv))) return -EFAULT;
    } else {
        top = (top - bytes) & ~15u;
        if (top < floor) return -E2BIG;
    }
    if (!stack_copy(pd, top, words, bytes)) return -EFAULT;
    *sp = top;
    return 0;
}

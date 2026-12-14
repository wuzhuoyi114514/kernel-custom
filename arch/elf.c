#include "debug.h"
#include "memory.h"
#include "shell_api.h"
#include "shell_state.h"

enum { ET_EXEC = 2, ET_DYN = 3, PT_DYNAMIC = 2, PT_INTERP = 3, PF_X = 1, PF_W = 2 };

/* Load directly into the new address space through the identity map. The
 * caller discards the whole directory on failure. No file-sized allocation. */
static bool load_segment(vfs_node_t *node, uint32_t *pd, const struct elf32_phdr *p) {
    for (uint32_t off = 0; off < p->p_memsz; ) {
        uint32_t va = p->p_vaddr + off;
        uint32_t page = va & ~4095u;
        uint32_t frame = page_get_phys(pd, page);
        if (!frame) {
            frame = pmm_alloc_frame();
            if (!frame) return false;
            if (!paging_map_user_page(pd, page, frame)) {
                pmm_free_frame(frame);
                return false;
            }
            memset((void *)frame, 0, 4096);
        } else if (!paging_user_buffer(pd, page, 4096, true)) {
            return false;
        }
        uint32_t n = 4096 - (va - page);
        if (n > p->p_memsz - off) n = p->p_memsz - off;
        if (off < p->p_filesz) {
            uint32_t count = p->p_filesz - off;
            if (count > n) count = n;
            if (vfs_read(node, p->p_offset + off, count, (uint8_t *)(frame + va-page)) != (int)count)
                return false;
        }
        off += n;
    }
    return true;
}

/* A static PIE may carry its own relocation tables. Its startup code
 * handles them. Reject dependencies that need an external dynamic linker. */
static bool self_contained(vfs_node_t *node, const struct elf32_phdr *p) {
    uint32_t item[2];
    if (p->p_filesz > 65536 || p->p_filesz % sizeof(item)) return false;
    for (uint32_t off = 0; off < p->p_filesz; off += sizeof(item)) {
        if (vfs_read(node, p->p_offset + off, sizeof(item), (uint8_t *)item) != sizeof(item))
            return false;
        if (item[0] == 0) return true;   /* DT_NULL */
        if (item[0] == 1) return false;  /* DT_NEEDED */
    }
    return false;
}

/* Only the main object may name an interpreter. A NULL path buffer means
 * we are loading that interpreter, which must be a self-contained ET_DYN. */
static bool load_object(vfs_node_t *node, uint32_t *pd, struct elf_image *out, char *interp) {
    struct elf32_ehdr h;
    if (!node || !pd || !out || node->type != VFS_TYPE_FILE || node->size < sizeof(h) ||
        vfs_read(node, 0, sizeof(h), (uint8_t *)&h) != sizeof(h)) return false;
    if (memcmp(h.e_ident, "\177ELF", 4) || h.e_ident[4] != ELF32_CLASS_32 ||
        h.e_ident[5] != ELF32_DATA_LSB || h.e_ident[6] != ELF32_VERSION_CURRENT ||
        (h.e_ident[7] != 0 && h.e_ident[7] != 3) || h.e_machine != ELF32_MACHINE_386 ||
        h.e_version != ELF32_VERSION_CURRENT || (h.e_type != ET_EXEC && h.e_type != ET_DYN) ||
        h.e_ehsize != sizeof(h) || h.e_phentsize != sizeof(struct elf32_phdr) ||
        !h.e_phnum || h.e_phnum > 128 || (!interp && h.e_type != ET_DYN)) return false;

    uint32_t bytes = h.e_phnum * sizeof(struct elf32_phdr);
    if (h.e_phoff > node->size || bytes > node->size - h.e_phoff) return false;
    struct elf32_phdr *ph = kmalloc(bytes);
    if (!ph) return false;
    bool ok = false, executable = false;
    if (vfs_read(node, h.e_phoff, bytes, (uint8_t *)ph) != (int)bytes) goto done;

    /* Both ABIs use ELFOSABI_NONE. The native linker script reserves
     * 8..9 MiB, Linux ET_EXEC uses the high window, static PIE uses a bias. */
    bool linux_abi = h.e_type == ET_DYN || h.e_entry >= LINUX_BASE;
    uint32_t bias = h.e_type == ET_DYN ? LINUX_BASE : 0;
    uint32_t low = linux_abi ? LINUX_BASE : USER_PROGRAM_BASE;
    uint32_t high = linux_abi ? LINUX_MMAP_BASE : USER_PROGRAM_BASE + USER_PROGRAM_MAX_SIZE;
    if (!interp) {
        bias = low = LINUX_INTERP_BASE;
        high = LINUX_LIMIT - LINUX_STACK_SIZE - 4096;
    }
    if (h.e_entry >= high - bias || h.e_entry + bias < low) goto done;
    struct elf_image result = {.entry = h.e_entry + bias, .linux_abi = linux_abi, .phnum = h.e_phnum};

    for (unsigned i = 0; i < h.e_phnum; i++) {
        const struct elf32_phdr *p = ph + i;
        if (p->p_type != PT_INTERP) continue;
        if (!linux_abi || !interp || *interp || p->p_filesz < 2 ||
            p->p_filesz > SHELL_CWD_PATH_MAX || p->p_offset > node->size ||
            p->p_filesz > node->size - p->p_offset ||
            vfs_read(node, p->p_offset, p->p_filesz, (uint8_t *)interp) != (int)p->p_filesz ||
            interp[0] != '/' || interp[p->p_filesz - 1]) goto done;
        for (unsigned j = 1; j < p->p_filesz - 1; j++) if (!interp[j]) goto done;
    }
    for (unsigned i = 0; i < h.e_phnum; i++) {
        struct elf32_phdr *p = ph + i;
        if (p->p_type != ELF32_PT_LOAD && p->p_type != PT_DYNAMIC) continue;
        if (p->p_offset > node->size || p->p_filesz > node->size - p->p_offset) goto done;
        if (p->p_type == PT_DYNAMIC) {
            if (!linux_abi || ((!interp || !*interp) && !self_contained(node, p))) goto done;
            continue;
        }
        if (p->p_filesz > p->p_memsz) goto done;
        if (!p->p_memsz) continue;
        if (p->p_vaddr >= high - bias) goto done;
        uint32_t va = p->p_vaddr += bias;
        if (va < low || p->p_memsz > high - va) goto done;
        if (p->p_align > 1 && ((p->p_align & (p->p_align-1)) ||
            ((va - p->p_offset) & (p->p_align-1)))) goto done;
        for (unsigned j = 0; j < i; j++) {
            if (ph[j].p_type == ELF32_PT_LOAD && ph[j].p_memsz &&
                va < ph[j].p_vaddr + ph[j].p_memsz && ph[j].p_vaddr < va + p->p_memsz) goto done;
        }
        if ((p->p_flags & PF_X) && result.entry >= va && result.entry - va < p->p_filesz)
            executable = true;
        if (p->p_offset <= h.e_phoff && h.e_phoff + bytes - p->p_offset <= p->p_filesz)
            result.phdr = va + (h.e_phoff - p->p_offset);
        if (va + p->p_memsz > result.brk) result.brk = va + p->p_memsz;
    }
    if (!executable || (interp && *interp && !result.phdr)) goto done;
    result.brk = (result.brk + 4095u) & ~4095u;
    for (unsigned i = 0; i < h.e_phnum; i++) {
        if (ph[i].p_type == ELF32_PT_LOAD && !load_segment(node, pd, ph+i)) goto done;
    }
    /* Shared edges of two segments have the union of their permissions. */
    if (linux_abi) {
        for (int write = 0; write <= 1; write++) {
            for (unsigned i = 0; i < h.e_phnum; i++) {
                const struct elf32_phdr *p = ph + i;
                if (p->p_type != ELF32_PT_LOAD || !p->p_memsz || !!(p->p_flags & PF_W) != write) continue;
                if (!paging_linux_protect(pd, p->p_vaddr & ~4095u,
                        (p->p_vaddr + p->p_memsz + 4095u) & ~4095u, write)) goto done;
            }
        }
    }
    *out = result;
    dbg_kv("elf", linux_abi ? "linux entry" : "entry", result.entry);
    ok = true;
done:
    kfree(ph);
    return ok;
}

bool load_elf_program_from_vfs(vfs_node_t *node, uint32_t *pd, struct elf_image *out) {
    char interp[SHELL_CWD_PATH_MAX] = {0};
    if (!load_object(node, pd, out, interp)) return false;
    out->program_entry = out->entry;
    if (*interp) {
        vfs_node_t loader;
        struct elf_image ld;
        if (!vfs_resolve_path(interp, &loader) || !load_object(&loader, pd, &ld, NULL)) {
            dbg_msg("elf", "missing or unsupported ELF interpreter");
            return false;
        }
        out->interp_base = LINUX_INTERP_BASE;
        out->entry = ld.entry;
    }
    return true;
}

#include "files.h"
#include <ext2.h>
#include <fs_runtime.h>
#include "linux64.h"
#include <sys/mman.h>

#define P 1UL
#define W 2UL
#define U 4UL
#define COW 512UL
#define SHARED_PAGE 1024UL
#define MMIO_PAGE 2048UL
#define NX (1UL << 63)
#define ADDR 0x000ffffffffff000UL
#define RW (PROT_READ | PROT_WRITE)
#define HEAP_BASE (USER_MIN + (1UL << 30))
#define MAP_BASE (USER_MIN + (8UL << 30))
#define MAP_END (USER_END - (1UL << 30))
#define PHYS(entry) ((void *)((entry) & ADDR))
static void *data_page(uint64_t entry) {
    uintptr_t pa = entry & ADDR;
    return (void *)(pa >= LOW_BASE && pa < LOW_END ? PHYSICAL_ALIAS + pa : pa);
}
static uintptr_t page_address(void *page) {
    return (uintptr_t)page & (USER_MIN - 1);
}
static bool window(uintptr_t lo, uintptr_t hi) {
    return hi > lo && ((lo >= LOW_BASE && hi <= LOW_END) || (lo >= USER_MIN && hi <= USER_END));
}
struct area {
    uintptr_t lo, hi;
    unsigned prot;
    struct area *next;
    /* File data spans [start, end). Keep its origin across VMA splits. */
    uintptr_t start, end, offset;
    unsigned ino;
    bool disk_shared, allow_write, sealed_shared;
    struct file *device; /* MMIO lease, retained across close until munmap */
};
struct mm {
    uint64_t *root;
    struct area *areas;
    uintptr_t brk;
};
uint64_t demand_faults, cow_faults, cow_copies;
uint64_t *vm_root(struct mm *m) {
    return m->root;
}
struct mm *vm_new(void) {
    struct mm *m = kcalloc(1, sizeof(*m));
    if (!m) return NULL;
    m->root = alloc_pages(1);
    if (!m->root) {
        kfree(m);
        return NULL;
    }
    uint64_t *top = alloc_pages(1), *dir = alloc_pages(1);
    if (!top || !dir) {
        if (top) page_put(top);
        if (dir) page_put(dir);
        page_put(m->root);
        kfree(m);
        return NULL;
    }
    memcpy(top, PHYS(kernel_root[0]), PAGE);
    memcpy(dir, PHYS(top[0]), PAGE);
    memset(dir + (LOW_BASE >> 21), 0, ((LOW_END - LOW_BASE) >> 21) * sizeof(*dir));
    top[0] = (uintptr_t)dir | P | W | U;
    m->root[0] = (uintptr_t)top | P | W | U;
    m->root[2] = kernel_root[2];
    m->brk = HEAP_BASE;
    return m;
}
static struct area *reserve(struct mm *m, uintptr_t lo, uintptr_t hi, unsigned prot) {
    if (!window(lo, hi) || (lo | hi) % PAGE) return NULL;
    struct area **p = &m->areas;
    while (*p && (*p)->hi <= lo)
        p = &(*p)->next;
    if (*p && (*p)->lo < hi) return NULL;
    struct area *v = kmalloc(sizeof(*v));
    if (!v) return NULL;
    *v = (struct area){.lo = lo, .hi = hi, .prot = prot, .next = *p};
    *p = v;
    return v;
}
static unsigned permissions(struct mm *m, uintptr_t va) {
    if (va >= HEAP_BASE && va < UP(m->brk)) return RW;
    for (struct area *v = m->areas; v && v->lo <= va; v = v->next)
        if (va < v->hi) return v->prot;
    return 0;
}
bool executable(struct mm *m, uintptr_t va) {
    return permissions(m, va) & PROT_EXEC;
}
static uint64_t *walk(struct mm *m, uintptr_t va, bool create) {
    if (!window(va, va + 1)) return NULL;
    uint64_t *table = m->root;
    for (unsigned shift = 39; shift > 12; shift -= 9) {
        uint64_t *entry = table + ((va >> shift) & 511);
        if (!*entry) {
            if (!create) return NULL;
            void *page = alloc_pages(1);
            if (!page) return NULL;
            *entry = (uintptr_t)page | P | W | U;
        }
        table = PHYS(*entry);
    }
    return table + ((va >> 12) & 511);
}
static void destroy(uint64_t *table, unsigned level) {
    for (unsigned i = 0; i < 512; i++)
        if (table[i] && (level == 1 || (table[i] & U))) {
            if (level > 1)
                destroy(PHYS(table[i]), level - 1);
            else if (!(table[i] & MMIO_PAGE))
                page_put(data_page(table[i]));
        }
    page_put(table);
}
void vm_free(struct mm *m) {
    if (!m) return;
    destroy(m->root, 4);
    flush_mappings(0, true);
    while (m->areas) {
        struct area *v = m->areas;
        m->areas = v->next;
        drop(v->device);
        kfree(v);
    }
    kfree(m);
}
static bool clone_entries(uint64_t *dst, uint64_t *src, unsigned level) {
    for (unsigned i = 0; i < 512; i++)
        if (src[i] && (level == 1 || (src[i] & U))) {
            if (level > 1) {
                uint64_t *table = dst[i] ? PHYS(dst[i]) : alloc_pages(1);
                if (!table) return false;
                dst[i] = (uintptr_t)table | P | W | U;
                if (!clone_entries(table, PHYS(src[i]), level - 1)) return false;
            } else {
                if (src[i] & MMIO_PAGE) continue;
                if ((src[i] & W) && !(src[i] & SHARED_PAGE)) src[i] = (src[i] & ~W) | COW;
                page_ref(data_page(src[i]));
                dst[i] = src[i];
            }
        }
    return true;
}
struct mm *vm_clone(struct mm *src) {
    struct mm *m = vm_new();
    if (!m) return NULL;
    m->brk = src->brk;
    struct area **tail = &m->areas;
    for (struct area *v = src->areas; v; v = v->next) {
        if (v->device) continue; /* Device mappings are never inherited. */
        *tail = kmalloc(sizeof(*v));
        if (!*tail) goto fail;
        **tail = *v;
        tail = &(*tail)->next;
        *tail = NULL;
    }
    bool ok = clone_entries(m->root, src->root, 4);
    tlb_flush(src->root);
    if (!ok) goto fail;
    return m;
fail:
    vm_free(m);
    return NULL;
}

/* Called both for a user page fault and before the kernel accesses user data.
 * Copyout must honor COW even when no user-mode store has faulted yet. */
static void *resolve(struct mm *m, uintptr_t va, bool write, bool exec) {
    unsigned prot = permissions(m, va);
    if (!(prot & PROT_READ) || (write && !(prot & PROT_WRITE)) || (exec && !(prot & PROT_EXEC)))
        return NULL;
    uint64_t *pte = walk(m, va, true);
    if (!pte || (*pte & MMIO_PAGE)) return NULL; /* No syscall copy through MMIO. */
    if (!*pte) {
        void *page = alloc_user_page();
        if (!page) return NULL;
        for (struct area *v = m->areas; v && v->lo <= va; v = v->next) {
            if (va >= v->hi || !v->ino || DOWN(va) >= v->end) continue;
            uintptr_t pos = DOWN(va) - v->start;
            unsigned len = MIN(PAGE, v->end - DOWN(va));
            vfs_node_t node = {.internal_id = v->ino};
            if (ext2_vfs_read(&node, v->offset + pos, len, page) != (int)len) {
                page_put(page);
                return NULL;
            }
            break;
        }
        *pte = page_address(page) | P | U | ((prot & PROT_WRITE) ? W : 0) |
               ((prot & PROT_EXEC) ? 0 : NX);
        demand_faults++;
    } else if (write && (*pte & COW)) {
        void *old = data_page(*pte), *page = old;
        if (page_refs(old) > 1) {
            page = alloc_user_page();
            if (!page) return NULL;
            memcpy(page, old, PAGE);
            cow_copies++;
        }
        *pte = (*pte & ~(ADDR | COW)) | page_address(page) | W;
        tlb_flush(m->root);
        if (old != page) page_put(old);
        cow_faults++;
    }
    return (uint8_t *)data_page(*pte) + (va % PAGE);
}
bool fault(struct mm *m, uintptr_t va, unsigned error) {
    if ((error & 8) || !(error & 4)) return false;
    return resolve(m, va, error & 2, error & 16) != NULL;
}
bool user_range(struct mm *m, uintptr_t va, size_t n, bool write) {
    if (!n) return true;
    if (!window(va, va + n)) return false;
    for (uintptr_t a = DOWN(va); a < va + n; a += PAGE)
        if (!resolve(m, a, write, false)) return false;
    return true;
}
bool user_string(struct mm *m, uintptr_t va, char *s, size_t cap) {
    for (size_t i = 0; i < cap; i++) {
        if ((!i || (va + i) % PAGE == 0) && !user_range(m, va + i, 1, false)) return false;
        if (!(s[i] = *(const char *)(va + i))) return true;
    }
    return false;
}

/* Mark the affected leaves non-present. If a table has no live children,
 * disconnect it too. Keep physical addresses until all CPUs drop stale TLB
 * and paging-structure cache entries, then release the disconnected tree.
 * Traversal skips holes, including large untouched anonymous ranges. */
static bool detach(uint64_t *table, unsigned shift, uintptr_t lo, uintptr_t hi) {
    unsigned first = (lo >> shift) & 511, last = ((hi - 1) >> shift) & 511;
    uintptr_t span = 1UL << shift;
    for (unsigned i = first; i <= last; i++) {
        if (!table[i]) continue;
        if (shift == 12)
            table[i] &= ~P;
        else {
            uintptr_t base = (lo & ~(span * 512 - 1)) + i * span;
            uintptr_t start = lo > base ? lo : base;
            if (detach(PHYS(table[i]), shift - 9, start, MIN(hi, base + span))) table[i] &= ~P;
        }
    }
    for (unsigned i = 0; i < 512; i++)
        if (table[i] & P) return false;
    return true;
}
static void release_detached(uint64_t *table, unsigned shift, uintptr_t lo, uintptr_t hi) {
    unsigned first = (lo >> shift) & 511, last = ((hi - 1) >> shift) & 511;
    uintptr_t span = 1UL << shift;
    for (unsigned i = first; i <= last; i++) {
        if (!table[i]) continue;
        if (!(table[i] & P)) {
            if (shift == 12) {
                if (!(table[i] & MMIO_PAGE)) page_put(data_page(table[i]));
            } else
                destroy(PHYS(table[i]), (shift - 12) / 9);
            table[i] = 0;
        } else if (shift > 12) {
            uintptr_t base = (lo & ~(span * 512 - 1)) + i * span;
            release_detached(PHYS(table[i]), shift - 9, lo > base ? lo : base,
                             MIN(hi, base + span));
        }
    }
}
static void zap(struct mm *m, uintptr_t lo, uintptr_t hi) {
    if (hi <= lo) return;
    detach(m->root, 39, lo, hi);
    tlb_flush(m->root);
    release_detached(m->root, 39, lo, hi);
}
static int remove_area(struct mm *m, uintptr_t lo, uintptr_t hi) {
    for (struct area **at = &m->areas; *at; at = &(*at)->next) {
        struct area *v = *at;
        if (lo < v->lo || hi > v->hi) continue;
        if (lo == v->lo && hi == v->hi) {
            *at = v->next;
            kfree(v);
        } else if (lo == v->lo)
            v->lo = hi;
        else if (hi == v->hi)
            v->hi = lo;
        else {
            uintptr_t old = v->hi;
            v->hi = lo;
            if (!reserve(m, hi, old, v->prot)) {
                v->hi = old;
                return -ENOMEM;
            }
        }
        zap(m, lo, hi);
        return 0;
    }
    return -EINVAL;
}
uintptr_t vm_stack(struct mm *m) {
    for (uintptr_t top = USER_END; top > MAP_END + STACK_SIZE; top -= STACK_SIZE + PAGE)
        if (!permissions(m, top - 1)) return reserve(m, top - STACK_SIZE, top, RW) ? top : 0;
    return 0;
}
void vm_unstack(struct mm *m, uintptr_t top) {
    if (remove_area(m, top - STACK_SIZE, top)) panic64("missing stack");
}
static uintptr_t mapping_gap(struct mm *m, size_t size) {
    uintptr_t lo = MAP_BASE;
    for (struct area *v = m->areas; v; v = v->next) {
        if (v->lo >= lo + size) break;
        if (v->hi > lo) lo = v->hi;
    }
    return lo;
}
long vm_call(struct task *t) {
    struct mm *m = t->proc->mm;
    uintptr_t arg = t->regs.rbx;
    if (t->regs.rax == SYS_BRK) {
        if (!arg) return m->brk;
        if (arg < HEAP_BASE || arg > MAP_BASE) return -ENOMEM;
        if (arg < m->brk) zap(m, UP(arg), UP(m->brk));
        return m->brk = arg;
    }
    if (t->regs.rax == SYS_MUNMAP) {
        uint64_t len = t->regs.rcx;
        if (!len || len > UINT64_MAX - (PAGE - 1)) return -EINVAL;
        size_t n = UP(len);
        if (arg % PAGE || arg < MAP_BASE || arg >= MAP_END || n > MAP_END - arg)
            return -EINVAL;
        return remove_area(m, arg, arg + n);
    }
    struct mmap_args a;
    if (!user_range(m, arg, sizeof(a), false)) return -1;
    memcpy(&a, (void *)arg, sizeof(a));
    struct file *shared = NULL;
    if (a.flags == MAP_SHARED) {
        if ((unsigned)a.fd >= MAX_FD || !(shared=t->proc->files[a.fd]) || !shared->pages ||
            a.addr || a.offset % PAGE || a.offset >= shared->node.size ||
            a.length > shared->node.size - a.offset) return -1;
    }
    if (!a.length || (!shared && a.flags != (MAP_ANONYMOUS | MAP_PRIVATE)) ||
        (a.prot != PROT_READ && a.prot != RW))
        return -1;
    size_t size = UP((uint64_t)a.length);
    uintptr_t lo = mapping_gap(m, size);
    if (lo > MAP_END - size || !reserve(m, lo, lo + size, a.prot)) return -1;
    if (shared) {
        for (unsigned i = 0; i < size; i += PAGE) {
            uint64_t *pte = walk(m,lo+i,true);
            if (!pte) { remove_area(m,lo,lo+size); return -1; }
            void *page = shared->pages[(a.offset+i)/PAGE];
            page_ref(page);
            *pte = page_address(page) | SHARED_PAGE | P | U | NX | (a.prot==RW ? W : 0);
        }
    }
    return lo;
}

struct elf_header {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t size, phsize, count, shsize, shnum, names;
};
struct segment {
    uint32_t type, flags;
    uint64_t offset, va, pa, filesz, memsz, align;
};
#define LINK_BASE (USER_MIN + (1UL << 29))
struct image_info {
    uintptr_t entry, phdr, phnum, base, start;
    char interp[PATH_LEN];
    bool linux_abi, secure;
    unsigned uid, gid;
};
static bool image(struct process *p, struct mm *m, vfs_node_t *node, struct image_info *info, bool linker) {
    struct elf_header h;
    if (ext2_vfs_read(node, 0, sizeof(h), (void *)&h) != sizeof(h) ||
        memcmp(h.ident, "\177ELF\2\1\1", 7) || h.machine != 62 || (h.type != 2 && h.type != 3) ||
        h.version != 1 || h.size != sizeof(h) || h.phsize != sizeof(struct segment) ||
        h.count > 64 || h.phoff > node->size || h.count * h.phsize > node->size - h.phoff)
        return false;
    if (linker && h.type != 3) return false;
    uintptr_t bias = h.type == 3 ? (linker ? LINK_BASE : USER_MIN) : 0;
    uintptr_t limit = linker ? HEAP_BASE : LINK_BASE;
    if (h.entry >= limit - bias) return false;
    info->start = bias + h.entry;
    if (!linker) {
        info->entry = info->start;
        info->phnum = h.count;
        info->linux_abi = h.type == 3 || h.entry < USER_MIN;
    }
    bool entry_valid = false;
    for (unsigned i = 0; i < h.count; i++) {
        struct segment s;
        if (ext2_vfs_read(node, h.phoff + i * sizeof(s), sizeof(s), (void *)&s) != sizeof(s))
            return false;
        if (s.type == 3) {
            if (linker || info->interp[0] || s.filesz < 2 || s.filesz > PATH_LEN ||
                s.offset > node->size || s.filesz > node->size - s.offset ||
                ext2_vfs_read(node, s.offset, s.filesz, (void *)info->interp) != (int)s.filesz ||
                info->interp[0] != '/' || info->interp[s.filesz - 1])
                return false;
            info->linux_abi = true;
        }
        if (s.type != 1 || (!s.memsz && !s.filesz)) continue;
        if (s.filesz > s.memsz || s.offset > node->size || s.filesz > node->size - s.offset ||
            s.va >= limit - bias || s.memsz > limit - bias - s.va ||
            (s.va % PAGE) != (s.offset % PAGE) || (s.flags & 3) == 3)
            return false;
        unsigned prot =
            PROT_READ | ((s.flags & 2) ? PROT_WRITE : 0) | ((s.flags & 1) ? PROT_EXEC : 0);
        uintptr_t va = bias + s.va;
        struct area *v = reserve(m, DOWN(va), UP(va + s.memsz), prot);
        if (!v) return false;
        if (s.filesz) {
            v->ino = node->internal_id;
            v->start = DOWN(va);
            v->end = va + s.filesz;
            v->offset = DOWN(s.offset);
        }
        if (!linker && h.phoff >= s.offset && h.phoff + h.count * h.phsize <= s.offset + s.filesz)
            info->phdr = va + h.phoff - s.offset;
        if (h.entry >= s.va && h.entry < s.va + s.memsz && (s.flags & 1)) entry_valid = true;
    }
    if (!entry_valid) return false;
    if (!linker && info->interp[0]) {
        vfs_node_t ld;
        info->base = LINK_BASE;
        return info->phdr && !lookup(p, info->interp, &ld) && permitted(p, &ld, 1) &&
               image(p, m, &ld, info, true);
    }
    return true;
}
static bool put(struct mm *m, uintptr_t pos, const void *data, size_t size) {
    const uint8_t *src = data;
    while (size) {
        size_t n = MIN(PAGE - pos % PAGE, size);
        void *dst = resolve(m, pos, true, false);
        if (!dst) return false;
        memcpy(dst, src, n);
        src += n;
        pos += n;
        size -= n;
    }
    return true;
}
static uintptr_t arguments(struct process *p, struct mm *m, struct mm *old, const char *path, uintptr_t argv,
                           uintptr_t envp, struct image_info *info) {
    uintptr_t words[560], sp = vm_stack(m);
    if (!sp) return 0;
    unsigned count = 1;
    for (unsigned which = 0; which < 2; which++) {
        uintptr_t vector = which ? envp : argv;
        for (unsigned i = 0;; i++) {
            char buf[4096];
            if (!vector) {
                if (which || i) break;
                strcpy(buf, path);
            } else {
                uintptr_t va = vector + i * sizeof(uintptr_t), ptr;
                if (!old || !user_range(old, va, sizeof(ptr), false)) return 0;
                memcpy(&ptr, (void *)va, sizeof(ptr));
                if (!ptr) break;
                if (!user_string(old, ptr, buf, sizeof(buf))) return 0;
            }
            if (i >= 256) return 0;
            size_t n = strlen(buf) + 1;
            sp -= n;
            if (!put(m, sp, buf, n)) return 0;
            words[count++] = sp;
        }
        if (!which) words[0] = count - 1;
        words[count++] = 0;
    }
    if (info->linux_abi) {
        uint8_t random[16];
        random_bytes(random, sizeof(random));
        sp -= strlen(path) + 1;
        if (!put(m, sp, path, strlen(path) + 1)) return 0;
        uintptr_t filename = sp;
        sp -= sizeof(random);
        if (!put(m, sp, random, sizeof(random))) return 0;
        uintptr_t aux[] = {3,  info->phdr,  4,  sizeof(struct segment),
                           5,  info->phnum, 6,  PAGE,
                           7,  info->base,  8,  0,
                           9,  info->entry, 11, p->ruid,
                           12, info->uid,  13, p->rgid,
                           14, info->gid,       17, HZ,
                           23, info->secure, 25, sp,
                           31, filename,    0,  0};
        memcpy(words + count, aux, sizeof(aux));
        count += COUNT(aux);
    }
    sp = (sp - count * sizeof(*words)) & ~15UL;
    return put(m, sp, words, count * sizeof(*words)) ? sp : 0;
}
int load_image(struct task *t, const char *path, uintptr_t argv, uintptr_t envp) {
    struct process *p = t->proc;
    if (p->threads != 1 || t->tid != p->pid) return -EBUSY;
    vfs_node_t node;
    int err = lookup(p, path, &node);
    if (err) return err;
    if (node.type != VFS_TYPE_FILE || !permitted(p, &node, 1)) return -EACCES;
    struct mm *m = vm_new();
    if (!m) return -ENOMEM;
    uintptr_t sp;
    struct image_info info = {0};
    if (!image(p, m, &node, &info, false)) {
        vm_free(m);
        return -ENOEXEC;
    }
    info.uid = !p->no_new_privs && (node.mode & 04000) ? node.uid : p->uid;
    info.gid = !p->no_new_privs && (node.mode & 02010) == 02010 ? node.gid : p->gid;
    info.secure = info.uid != p->ruid || info.gid != p->rgid;
    if (!(sp = arguments(p, m, p->mm, path, argv, envp, &info))) {
        vm_free(m);
        return -ENOEXEC;
    }
    struct mm *old = p->mm;
    p->mm = m;
    if (old) {
        activate(m->root);
        vm_free(old);
    }
    file_exec(p);
    p->linux_abi = info.linux_abi;
    p->uid = p->suid = info.uid;
    p->gid = p->sgid = info.gid;
    t->fs_base = t->clear_tid = t->set_tid = t->robust = 0;
    t->altstack = (struct sig_stack){0};
    for (unsigned i = 0; i < 64; i++)
        if (p->actions[i].handler != 1) p->actions[i] = (struct sig_action){0};
    strcpy(p->name, path);
    t->regs = (struct frame){.rip = info.start, .rsp = sp, .cs = 0x23, .ss = 0x1b, .flags = 0x202};
    t->stack = USER_END;
    fp_reset(t);
    return 0;
}

/* Split without moving file offsets or touching existing physical pages. */
static bool split_at(struct mm *m, uintptr_t pos) {
    for (struct area *v = m->areas; v && v->lo < pos; v = v->next) {
        if (pos >= v->hi) continue;
        struct area *right = kmalloc(sizeof(*right));
        if (!right) return false;
        *right = *v;
        if (right->device) right->device->refs++;
        right->lo = pos;
        v->next = right;
        v->hi = pos;
        break;
    }
    return true;
}
static int change_mapping(struct mm *m, uintptr_t lo, uintptr_t hi, int prot) {
    if (!window(lo, hi) || lo % PAGE) return -EINVAL;
    if (prot >= 0) {
        uintptr_t at = lo;
        for (struct area *v = m->areas; v && v->lo <= at && at < hi; v = v->next) {
            if (v->hi <= at) continue;
            if (v->device) return -EACCES;
            if (v->disk_shared && (prot & PROT_WRITE) && !v->allow_write) return -EACCES;
            if (v->sealed_shared && (prot & PROT_WRITE)) return -EACCES;
            at = v->hi;
        }
        if (at < hi) return -ENOMEM;
    }
    if (!split_at(m, lo) || !split_at(m, hi)) return -ENOMEM;
    struct area **at = &m->areas;
    while (*at && (*at)->lo < hi) {
        struct area *v = *at;
        if (v->lo >= lo) {
            if (prot < 0) {
                *at = v->next;
                drop(v->device);
                kfree(v);
                continue;
            }
            v->prot = prot;
        }
        at = &v->next;
    }
    if (prot < 0) {
        zap(m, lo, hi);
        return flush_mappings(0, true) ? 0 : -EIO;
    }
    for (uintptr_t pos = lo; pos < hi; pos += PAGE) {
        uint64_t *pte = walk(m, pos, false);
        if (!pte) {
            pos |= (1UL << 21) - PAGE;
            continue;
        }
        if (!*pte) continue;
        uint64_t bits = P | (prot ? U : 0) | ((prot & PROT_EXEC) ? 0 : NX);
        if (*pte & SHARED_PAGE) bits |= SHARED_PAGE;
        if (prot & PROT_WRITE)
            bits |= (*pte & SHARED_PAGE) || page_refs(data_page(*pte)) == 1 ? W : COW;
        *pte = (*pte & ADDR) | bits;
    }
    tlb_flush(m->root);
    return 0;
}
long linux_vm(struct task *t) {
    struct frame *r = &t->regs;
    struct mm *m = t->proc->mm;
    uintptr_t lo = r->rdi, n = r->rsi;
    if (r->rax == LX_brk) {
        if (lo >= HEAP_BASE && lo <= MAP_BASE) {
            if (lo < m->brk) zap(m, UP(lo), UP(m->brk));
            m->brk = lo;
        }
        return m->brk;
    }
    if (n > MAP_END - MAP_BASE || !n) return -EINVAL;
    n = UP(n);
    if (r->rax == LX_msync) {
        if (lo % PAGE || !window(lo, lo + n) || (r->rdx & ~7UL) || (r->rdx & 5) == 5)
            return -EINVAL;
        uintptr_t at = lo;
        for (struct area *v = m->areas; v && v->lo <= at && at < lo + n; v = v->next) {
            if (v->hi <= at) continue;
            if (v->disk_shared && !flush_mappings(v->ino, false)) return -EIO;
            at = v->hi;
        }
        if (at < lo + n) return -ENOMEM;
        return !(r->rdx & 4) || buffer_sync() ? 0 : -EIO;
    }
    if (r->rax == LX_munmap) return change_mapping(m, lo, lo + n, -1);
    if (r->rax == LX_madvise) {
        if (!window(lo, lo + n) || lo % PAGE) return -EINVAL;
        if (r->rdx == 4) {
            for (struct area *v = m->areas; v && v->lo < lo + n; v = v->next)
                if (v->device && v->hi > lo) return -EINVAL;
            zap(m, lo, lo + n); /* MADV_DONTNEED */
        } else if (r->rdx > 3 && r->rdx != 14 && r->rdx != 15)
            return -EINVAL;
        return 0;
    }
    unsigned prot = r->rdx;
    if ((prot & ~7) || (prot & 6) == 6) return -EACCES;
    if (prot) prot |= PROT_READ;
    if (r->rax == LX_mprotect) return change_mapping(m, lo, lo + n, prot);
    unsigned flags = r->r10;
    bool fixed = flags & (0x10 | 0x100000), anon = flags & 0x20;
    struct file *shared = !anon && r->r8 < MAX_FD ? t->proc->files[r->r8] : NULL;
    if (shared && shared->kind == USER_PCI) {
        if (t->proc->uid || flags != MAP_SHARED || (prot != PROT_READ && prot != RW))
            return -EACCES;
        long base = user_pci_window(shared, r->r9, n, prot & PROT_WRITE);
        if (base < 0) return base;
        lo = mapping_gap(m, n);
        if (lo > MAP_END - n) return -ENOMEM;
        struct area *v = reserve(m, lo, lo + n, prot);
        if (!v) return -ENOMEM;
        v->device = shared;
        shared->refs++;
        for (uintptr_t pos = 0; pos < n; pos += PAGE) {
            uint64_t *pte = walk(m, lo + pos, true);
            if (!pte) {
                change_mapping(m, lo, lo + n, -1);
                return -ENOMEM;
            }
            *pte = (base + pos) | P | U | NX | MMIO_PAGE | PAGE_PCD | PAGE_PWT |
                   (prot & PROT_WRITE ? W : 0);
        }
        return lo;
    }
    if (shared && shared->kind == SHARED) {
        bool writable_shared = (flags & 3) == MAP_SHARED;
        if ((flags & 3) != MAP_PRIVATE && !writable_shared) return -EINVAL;
        if (prot & PROT_EXEC) return -EACCES;
        if (writable_shared && (prot & PROT_WRITE) && (shared->seals & 8)) return -EPERM;
        if (r->r9 % PAGE || r->r9 >= shared->node.size ||
            r->rsi > shared->node.size - r->r9) return -EINVAL;
        if (!fixed) lo = mapping_gap(m, n);
        if (lo < MAP_BASE || lo > MAP_END - n || lo % PAGE) return -ENOMEM;
        if (fixed && !(flags & 0x100000)) {
            int err = change_mapping(m, lo, lo + n, -1);
            if (err) return err;
        }
        struct area *v = reserve(m, lo, lo + n, prot);
        if (!v) return fixed ? -EEXIST : -ENOMEM;
        v->sealed_shared = writable_shared && (shared->seals & 8);
        for (uintptr_t pos = 0; pos < n; pos += PAGE) {
            uint64_t *pte = walk(m, lo + pos, true);
            if (!pte) { change_mapping(m, lo, lo + n, -1); return -ENOMEM; }
            void *page = shared->pages[(r->r9 + pos) / PAGE];
            page_ref(page);
            *pte = page_address(page) | P | (prot ? U : 0) | NX |
                   (writable_shared ? SHARED_PAGE : 0) |
                   (prot & PROT_WRITE ? (writable_shared ? W : COW) : 0);
        }
        return lo;
    }
    bool disk_shared = (flags & 3) == MAP_SHARED && !anon;
    if ((flags & 3) != MAP_PRIVATE && !disk_shared) return -EOPNOTSUPP;
    vfs_node_t node = {0};
    if (!anon) {
        int err = file_mapping(t->proc, r->r8, &node);
        if (err) return err;
        if (r->r9 % PAGE || r->r9 > UINT32_MAX) return -EINVAL;
        if (disk_shared) {
            if (!shared || r->r9 >= node.size || n > UP((uintptr_t)node.size - r->r9))
                return -EINVAL;
            if (n > 16 * 1024 * 1024UL) return -ENOMEM;
            if (prot & PROT_WRITE) {
                if ((shared->flags & 3) != O_RDWR) return -EACCES;
                if (!clear_setid(t->proc, &node)) return -EIO;
            }
        }
    }
    if (!fixed) lo = mapping_gap(m, n);
    if (lo < MAP_BASE || lo > MAP_END - n || lo % PAGE) return -ENOMEM;
    if (fixed && !(flags & 0x100000)) {
        int err = change_mapping(m, lo, lo + n, -1);
        if (err) return err;
    }
    struct area *v = reserve(m, lo, lo + n, prot);
    if (!v) return flags & 0x100000 ? -EEXIST : -ENOMEM;
    if (!anon) {
        v->ino = node.internal_id;
        v->offset = r->r9;
        v->start = lo;
        v->end = lo + (node.size > r->r9 ? MIN(n, node.size - r->r9) : 0);
        if (disk_shared) {
            v->disk_shared = true;
            v->allow_write = !!(prot & PROT_WRITE);
            for (uintptr_t pos = 0; pos < n; pos += PAGE) {
                uint64_t *pte = walk(m, lo + pos, true);
                void *page = pte ? map_disk_page(&node, r->r9 + pos, v->allow_write) : NULL;
                if (!page) { change_mapping(m, lo, lo + n, -1); return -ENOMEM; }
                *pte = page_address(page) | SHARED_PAGE | P | (prot ? U : 0) |
                       ((prot & PROT_EXEC) ? 0 : NX) | (v->allow_write ? W : 0);
            }
        }
    }
    return lo;
}

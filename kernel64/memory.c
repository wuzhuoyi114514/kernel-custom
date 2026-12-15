#include "kernel.h"

/* PML4[2] preserves a supervisor alias of the entire direct map even for
 * tasks that map an executable in the low 4..64 MiB window. */
_Alignas(PAGE) uint64_t kernel_root[512];
static _Alignas(PAGE) uint64_t pdpt[512], low[512];
static uint64_t (*pd)[512];
extern char text64_start[], text64_end[], data64_start[];
uint64_t total_pages, free_pages, heap_pages, max_phys;

/* Each usable EFI extent pays for its own reference counts. No bitmap for
 * holes or uninstalled RAM. Allocate highest extents first to preserve DMA32. */
struct region {
    struct region *next;
    uintptr_t base;
    size_t pages, hint;
    uint16_t refs[];
};
static struct region *regions;
static void add_region(uint64_t base, uint64_t bytes) {
    size_t count = bytes / PAGE;
    size_t meta = UP(sizeof(struct region) + count * sizeof(uint16_t)) / PAGE;
    if (count <= meta) return;
    struct region *r = memset((void *)base, 0, meta * PAGE);
    r->base = base + meta * PAGE;
    r->pages = count - meta;
    struct region **at = &regions;
    while (*at && (*at)->base > base)
        at = &(*at)->next;
    r->next = *at;
    *at = r;
    total_pages += r->pages;
}

static void *alloc_below(size_t count, uintptr_t limit) {
    if (!count || count > free_pages) return NULL;
    for (struct region *r = regions; r; r = r->next) {
        if (r->base >= limit) continue;
        size_t run = 0, end = MIN(r->pages, (limit - r->base) / PAGE);
        for (size_t i = r->hint; i < end; i++) {
            if (r->refs[i]) {
                run = 0;
                continue;
            }
            if (++run < count) continue;
            size_t start = i + 1 - count;
            for (size_t j = start; j <= i; j++)
                r->refs[j] = 1;
            while (r->hint < r->pages && r->refs[r->hint])
                r->hint++;
            free_pages -= count;
            return memset((void *)(r->base + start * PAGE), 0, count * PAGE);
        }
    }
    return NULL;
}

void *alloc_user_page(void) {
    /* Only data pages may use the high alias of the 4..64 MiB window.
     * Allocate high RAM first when available, preserving DMA32 pages. */
    for (struct region *r = regions; r && r->base > UINT32_MAX; r = r->next)
        if (r->base < max_phys && r->hint < r->pages) return alloc_below(1, max_phys);
    return alloc_below(1, PHYSICAL_ALIAS + LOW_END);
}
void *alloc_pages(size_t count) {
    return alloc_below(count, max_phys);
}

/* The inherited AHCI and legacy USB engines use 32-bit DMA addresses. */
void *pmm_alloc_page(void) {
    return alloc_below(1, 1UL << 32);
}
void pmm_free_frame(uint32_t frame) {
    page_put((void *)(uintptr_t)frame);
}

/* PCI BARs are configured once on the BSP before the APs start. */
bool paging_map_mmio64(uint64_t base, uint64_t size) {
    if (!base || !size || base >= max_phys || size > max_phys - base) return false;
    for (uint64_t i = base >> 21; i <= ((base + size - 1) >> 21); i++)
        pd[i / 512][i % 512] |= PAGE_PWT | PAGE_PCD;
    activate(kernel_root);
    return true;
}

static struct region *owner(void *p) {
    for (struct region *r = regions; r; r = r->next) {
        uintptr_t off = (uintptr_t)p - r->base;
        if (off < r->pages * PAGE && !(off % PAGE) && r->refs[off / PAGE]) return r;
    }
    panic64("invalid page reference");
}
unsigned page_refs(void *p) {
    struct region *r = owner(p);
    return r->refs[((uintptr_t)p - r->base) / PAGE];
}
void page_ref(void *p) {
    struct region *r = owner(p);
    if (!++r->refs[((uintptr_t)p - r->base) / PAGE]) panic64("reference overflow");
}
void page_put(void *p) {
    struct region *r = owner(p);
    size_t i = ((uintptr_t)p - r->base) / PAGE;
    if (!--r->refs[i]) {
        r->hint = MIN(i, r->hint);
        free_pages++;
    }
}

/* Power-of-two slabs return even the final empty page to the PMM. Objects
 * larger than half a page get their own contiguous extent. All allocator
 * users run at boot or under the kernel lock. */
struct slab {
    struct slab *next;
    void *free;
    size_t size, live;
};
static struct slab *classes[8];
void *kmalloc(size_t n) {
    if (!n || n > USER_MIN) return NULL;
    size_t size = 16, index = 0;
    while (size < n && size < PAGE) {
        size <<= 1;
        index++;
    }
    struct slab *s;
    if (size == PAGE) {
        size_t pages = UP(n + sizeof(*s)) / PAGE;
        if (!(s = alloc_pages(pages))) return NULL;
        s->size = pages * PAGE - sizeof(*s);
        heap_pages += pages;
        return s + 1;
    }
    for (s = classes[index]; s && !s->free; s = s->next) {
    }
    if (!s) {
        if (!(s = alloc_pages(1))) return NULL;
        heap_pages++;
        s->size = size;
        s->next = classes[index];
        classes[index] = s;
        for (size_t off = sizeof(*s); off + size <= PAGE; off += size) {
            void **slot = (void **)((char *)s + off);
            *slot = s->free;
            s->free = slot;
        }
    }
    void *p = s->free;
    s->free = *(void **)p;
    s->live++;
    return p;
}
void kfree(void *p) {
    if (!p) return;
    struct slab *s = (void *)DOWN((uintptr_t)p);
    if (s->size > PAGE / 2) {
        size_t pages = (s->size + sizeof(*s)) / PAGE;
        heap_pages -= pages;
        while (pages)
            page_put((char *)s + --pages * PAGE);
        return;
    }
    *(void **)p = s->free;
    s->free = p;
    if (--s->live) return;
    struct slab **at = &classes[__builtin_ctzl(s->size) - 4];
    while (*at != s)
        at = &(*at)->next;
    *at = s->next;
    page_put(s);
    heap_pages--;
}
void *kcalloc(size_t count, size_t n) {
    if (__builtin_mul_overflow(count, n, &n)) return NULL;
    void *p = kmalloc(n);
    return p ? memset(p, 0, n) : NULL;
}
void *krealloc(void *p, size_t n) {
    if (!p) return kmalloc(n);
    if (!n) {
        kfree(p);
        return NULL;
    }
    struct slab *s = (void *)DOWN((uintptr_t)p);
    if (s->size >= n) return p;
    void *q = kmalloc(n);
    if (q) {
        memcpy(q, p, s->size);
        kfree(p);
    }
    return q;
}

void memory_start(struct multiboot_info *mb) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000001));
    if (!(d & (1u << 20))) panic64("NX required");
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000008));
    max_phys = 1UL << MIN(a & 255, 39u);
    const uint64_t nx = 1UL << 63;
    /* Move the large array of page directories out of static kernel BSS.
     * The firmware identity mapping is still active here. Carve the array
     * from the start of a conventional memory extent below 4 GiB. */
    if (!(mb->flags & (1 << 6))) panic64("no memory map");
    uintptr_t p = mb->mmap_addr, end = p + mb->mmap_length;
    size_t bytes = (max_phys >> 30) * PAGE;
    while (p + sizeof(struct multiboot_mmap_entry) <= end) {
        struct multiboot_mmap_entry *e = (void *)p;
        if (e->size < 20 || e->size > end - p - 4) panic64("bad memory map");
        p += 4 + e->size;
        if (e->type == 1 && !e->addr_high && e->addr_low >= LOW_END && e->addr_low % PAGE == 0 &&
            e->addr_low <= (1UL << 32) - bytes && (e->len_high || e->len_low >= bytes)) {
            pd = (void *)(uintptr_t)e->addr_low;
            break;
        }
    }
    if (!pd) panic64("no space for page directories");
    kernel_root[2] = kernel_root[0] = (uintptr_t)pdpt | 3;
    for (unsigned i = 0; i < max_phys >> 30; i++) {
        pdpt[i] = (uintptr_t)pd[i] | 3;
        for (unsigned j = 0; j < 512; j++)
            pd[i][j] = ((uint64_t)i << 30) | (j << 21) | 0x83 | nx;
    }
    /* Keep zero unmapped. Only kernel text and the reserved AP trampoline
     * execute in the direct map. Make the ELF text and rodata read-only. */
    pd[0][0] = (uintptr_t)low | 3;
    for (uintptr_t va = PAGE; va < 2 * 1024 * 1024; va += PAGE) {
        uint64_t flags = PAGE_PRESENT;
        if (va < (uintptr_t)text64_start || va >= (uintptr_t)data64_start) flags |= PAGE_WRITE;
        if ((va < (uintptr_t)text64_start || va >= (uintptr_t)text64_end) &&
            va != mb->ap_start_page)
            flags |= nx;
        low[va / PAGE] = va | flags;
    }
    uint64_t cr4;
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    if (cr4 & (1 << 12)) panic64("five-level firmware paging unsupported");
    cr4 &= ~((1UL << 17) | (1UL << 7)); /* PCIDE and PGE, discard firmware translations */
    __asm__ volatile("mov %0,%%cr4" ::"r"(cr4) : "memory");
    __asm__ volatile("rdmsr; or $0x800,%%eax; wrmsr" ::"c"(0xc0000080) : "rax", "rdx", "cc");
    activate(kernel_root);
    p = mb->mmap_addr;
    while (p + sizeof(struct multiboot_mmap_entry) <= end) {
        struct multiboot_mmap_entry *e = (void *)p;
        if (e->size < 20 || e->size > end - p - 4) panic64("bad memory map");
        p += 4 + e->size;
        uint64_t base = ((uint64_t)e->addr_high << 32) | e->addr_low;
        uint64_t len = ((uint64_t)e->len_high << 32) | e->len_low;
        if (e->type != 1 || base >= max_phys || base < 0x100000 || base % PAGE) continue;
        uintptr_t limit = base + MIN(len, max_phys - base);
        if (base == (uintptr_t)pd) base += bytes;
        if (base < LOW_BASE) {
            add_region(base, MIN(limit, LOW_BASE) - base);
            base = LOW_BASE;
        }
        if (base < LOW_END && limit > base) {
            add_region(PHYSICAL_ALIAS + base, MIN(limit, LOW_END) - base);
            base = LOW_END;
        }
        if (base < limit) add_region(base, limit - base);
    }
    free_pages = total_pages;
    if (!regions) panic64("no free memory");
    struct region *first = regions;
    while (first && first->base >= max_phys)
        first = first->next;
    if (!first) panic64("no identity mapped RAM");
    print("PMM managed=%u KiB first=%x\n", total_pages * 4, first->base);
    size_t before = free_pages;
    uint8_t *probe = kcalloc(1, 32);
    if (!probe) panic64("heap unavailable");
    probe[31] = 123;
    probe = krealloc(probe, 65536);
    if (!probe || probe[31] != 123 || probe[65535]) panic64("heap grow");
    kfree(probe);
    if (free_pages != before || heap_pages) panic64("heap reclaim");
    print("heap grow and release OK\n");
}

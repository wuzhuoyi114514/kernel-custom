#include "../include/memory.h"
#include "../include/debug.h"
#include "../include/vga.h"
#include "errno.h"

#define PAGE_SIZE              4096u

/* Allocated frames are dereferenced through their identity mapping. */
#define MAX_PHYS_MEM_BYTES     (128u * 1024u * 1024u)
#define MAX_FRAMES             (MAX_PHYS_MEM_BYTES / PAGE_SIZE)
#define FRAME_BITMAP_BYTES     (MAX_FRAMES / 8u)

#define IDENTITY_TABLES        (IDENTITY_MAP_BYTES / (4u * 1024u * 1024u))

#define HEAP_SIZE              (512u * 1024u)
#define HEAP_ALIGN             16u
#define BLOCK_MAGIC            0xC0FFEE42u

extern char kernel_end;
extern void panic(const char *msg);

typedef struct heap_block {
    uint32_t magic;
    uint32_t size;
    uint8_t free;
    uint8_t _pad[3];
    struct heap_block *next;
    struct heap_block *prev;
} heap_block_t;

static __attribute__((aligned(HEAP_ALIGN))) uint8_t g_heap[HEAP_SIZE];
static heap_block_t *g_heap_head = NULL;
static bool g_heap_ready = false;

static uint32_t g_total_memory_bytes = 0;
static uint32_t g_total_frames = 0;
static uint32_t g_managed_frames = 0;
static uint32_t g_frame_bitmap[FRAME_BITMAP_BYTES / 4u];
static uint16_t shared_refs[MAX_FRAMES];
static uint32_t g_page_directory[1024] __attribute__((aligned(PAGE_SIZE)));
static uint32_t g_page_tables[IDENTITY_TABLES][1024] __attribute__((aligned(PAGE_SIZE)));
static bool g_paging_ready = false;

#define USER_SPACE_PDE   (USER_PROGRAM_BASE >> 22)
#define USER_SPACE_LIMIT USER_STACK_TOP

static uint32_t align_up_u32(uint32_t value, uint32_t align) {
    return (value + align - 1u) & ~(align - 1u);
}

static size_t align_up(size_t value, size_t align) {
    return (value + align - 1u) & ~(align - 1u);
}

static uint8_t *block_payload(heap_block_t *block) {
    return (uint8_t *)block + align_up(sizeof(heap_block_t), HEAP_ALIGN);
}

static heap_block_t *payload_block(void *ptr) {
    return (heap_block_t *)((uint8_t *)ptr - align_up(sizeof(heap_block_t), HEAP_ALIGN));
}

static void split_block(heap_block_t *block, size_t size) {
    size_t header_size = align_up(sizeof(heap_block_t), HEAP_ALIGN);
    size_t total_needed = header_size + align_up(size, HEAP_ALIGN);

    if (block->size <= total_needed + header_size + HEAP_ALIGN) {
        return;
    }

    uint8_t *base = (uint8_t *)block;
    heap_block_t *new_block = (heap_block_t *)(base + total_needed);
    new_block->magic = BLOCK_MAGIC;
    new_block->size = block->size - total_needed;
    new_block->free = 1;
    new_block->next = block->next;
    new_block->prev = block;

    if (new_block->next) {
        new_block->next->prev = new_block;
    }

    block->next = new_block;
    block->size = total_needed;
}

static void merge_with_next(heap_block_t *block) {
    if (!block || !block->next || !block->next->free) {
        return;
    }

    uint8_t *expected = (uint8_t *)block + block->size;
    if ((uint8_t *)block->next != expected) {
        return;
    }

    heap_block_t *next = block->next;
    block->size += next->size;
    block->next = next->next;
    if (block->next) {
        block->next->prev = block;
    }
}

static uint32_t frame_index(uint32_t phys_addr) {
    return phys_addr / PAGE_SIZE;
}

static void set_frame(uint32_t frame) {
    g_frame_bitmap[frame / 32u] |= (1u << (frame % 32u));
}

static void clear_frame(uint32_t frame) {
    g_frame_bitmap[frame / 32u] &= ~(1u << (frame % 32u));
}

static bool test_frame(uint32_t frame) {
    return (g_frame_bitmap[frame / 32u] >> (frame % 32u)) & 1u;
}

static void reserve_range(uint32_t start_phys, uint32_t size) {
    if (size == 0) {
        return;
    }

    uint32_t start = start_phys & 0xFFFFF000u;
    uint64_t end64 = ((uint64_t)start_phys + size + PAGE_SIZE - 1u) &
                     ~(uint64_t)(PAGE_SIZE - 1u);
    uint32_t end = end64 > g_total_memory_bytes ? g_total_memory_bytes : (uint32_t)end64;

    for (uint32_t addr = start; addr < end; addr += PAGE_SIZE) {
        uint32_t frame = frame_index(addr);
        if (frame < g_total_frames) {
            set_frame(frame);
        }
    }
}

static void free_range(uint32_t start_phys, uint32_t size) {
    if (size == 0) {
        return;
    }

    /* Only whole pages inside a usable range may be allocated. */
    uint64_t start64 = ((uint64_t)start_phys + PAGE_SIZE - 1u) &
                       ~(uint64_t)(PAGE_SIZE - 1u);
    uint64_t end64 = ((uint64_t)start_phys + size) & ~(uint64_t)(PAGE_SIZE - 1u);
    if (start64 >= g_total_memory_bytes) return;
    uint32_t start = (uint32_t)start64;
    uint32_t end = end64 > g_total_memory_bytes ? g_total_memory_bytes : (uint32_t)end64;

    for (uint32_t addr = start; addr < end; addr += PAGE_SIZE) {
        uint32_t frame = frame_index(addr);
        if (frame < g_total_frames) {
            clear_frame(frame);
        }
    }
}

static void identity_map_page(uint32_t phys_addr, uint32_t flags) {
    if (phys_addr >= IDENTITY_MAP_BYTES) {
        return;
    }

    uint32_t pde = phys_addr >> 22;
    uint32_t pte = (phys_addr >> 12) & 0x3FFu;
    uint32_t table_phys = (uint32_t)&g_page_tables[pde][0];

    g_page_directory[pde] |= table_phys | PAGE_PRESENT | PAGE_WRITE | (flags & PAGE_USER);
    g_page_tables[pde][pte] = (phys_addr & 0xFFFFF000u) | PAGE_PRESENT | (flags & (PAGE_WRITE | PAGE_USER));
}

static void identity_map_range(uint32_t start_phys, uint32_t size, uint32_t flags) {
    if (size == 0) {
        return;
    }

    uint32_t start = start_phys & 0xFFFFF000u;
    uint32_t end = align_up_u32(start_phys + size, PAGE_SIZE);
    if (end > IDENTITY_MAP_BYTES) {
        end = IDENTITY_MAP_BYTES;
    }

    for (uint32_t addr = start; addr < end; addr += PAGE_SIZE) {
        identity_map_page(addr, flags);
    }
}

static void load_page_directory(uint32_t *pd) {
    uint32_t pd_phys = (uint32_t)pd;
    __asm__ __volatile__("mov %0, %%cr3" : : "r"(pd_phys));
}

static void enable_paging(void) {
    load_page_directory(&g_page_directory[0]);

    uint32_t cr0;
    __asm__ __volatile__("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= 0x80000000u;
    __asm__ __volatile__("mov %0, %%cr0" : : "r"(cr0));
}

struct page_fault_frame {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, orig_esp, ebx, edx, ecx, eax;
    uint32_t error_code;
    uint32_t eip, cs, eflags;
    uint32_t user_esp, user_ss;
};

extern uint32_t task_fault(uint32_t signal);
extern void print_hex(uint32_t val);

static uint32_t read_cr2(void) {
    uint32_t value;
    __asm__ __volatile__("mov %%cr2, %0" : "=r"(value));
    return value;
}

uint32_t page_fault_handler(struct page_fault_frame *frame) {
    uint32_t cr2 = read_cr2();
    uint32_t err = frame->error_code;

    dbg_kv("mm", "cr2", cr2);
    dbg_kv("mm", "eip", frame->eip);
    dbg_kv("mm", "err", err);

    if ((frame->cs & 3) == 3) return task_fault(11); /* SIGSEGV */

    vga_set_color(COLOR_WHITE, COLOR_RED);
    vga_puts("\nKernel page fault at 0x");
    print_hex(cr2);
    vga_puts(", eip=0x");
    print_hex(frame->eip);
    vga_puts("\n");
    vga_reset_color();
    dbg_msg("mm", "kernel page fault, halting");
    __asm__ __volatile__("cli; hlt");
    while (1);
}

void heap_init(void) {
    if (g_heap_ready) {
        return;
    }

    g_heap_head = (heap_block_t *)g_heap;
    g_heap_head->magic = BLOCK_MAGIC;
    g_heap_head->size = HEAP_SIZE;
    g_heap_head->free = 1;
    g_heap_head->next = NULL;
    g_heap_head->prev = NULL;
    g_heap_ready = true;
    dbg_kv("mm", "heap_base", (uint32_t)g_heap);
    dbg_kv("mm", "heap_size", HEAP_SIZE);
}

/* Validate variable-length MB1 descriptors before advancing. Firmware RAM
 * above 4 GiB must never wrap into an apparently usable low-memory range. */
static struct multiboot_mmap_entry *mmap_next(struct multiboot_info *mb,
                                             uint32_t *offset) {
    if (*offset > mb->mmap_length || mb->mmap_length - *offset < 24u ||
        mb->mmap_addr > UINT32_MAX - mb->mmap_length) return NULL;
    struct multiboot_mmap_entry *entry =
        (struct multiboot_mmap_entry *)(mb->mmap_addr + *offset);
    if (entry->size < 20u || entry->size > mb->mmap_length - *offset - 4u)
        return NULL;
    *offset += entry->size + 4u;
    return entry;
}

/* The firmware often places ACPI tables near the top of low RAM. Map only
 * table pages backed by firmware descriptors, before user PDs are cloned. */
bool paging_map_acpi(struct multiboot_info *mb, uint64_t address, uint32_t length) {
    if (!address || address > UINT32_MAX || !length ||
        length > 0x100000000ULL - address) return false;
    uint64_t end = address + length;
    if (address < USER_STACK_TOP && end > USER_PROGRAM_BASE) return false;
    if (end <= 0x100000u) return true; /* BIOS ROM / EBDA */
    if (!mb || !(mb->flags & (1u << 6)) || !mb->mmap_addr ||
        (uint64_t)mb->mmap_addr + mb->mmap_length > IDENTITY_MAP_BYTES) return false;

    uint32_t offset = 0;
    struct multiboot_mmap_entry *entry;
    while ((entry = mmap_next(mb, &offset))) {
        /* SeaBIOS also uses E820 reserved RAM for its tables. */
        if (entry->type != 3 && entry->type != 4 &&
            !(entry->type == 2 && !(mb->flags & MB_INFO_ACPI_RSDP))) continue;
        uint64_t size = ((uint64_t)entry->len_high << 32) | entry->len_low;
        if (entry->addr_high || address < entry->addr_low || end - entry->addr_low > size)
            continue;
        for (uint64_t page = address & ~0xFFFULL; page < end; page += PAGE_SIZE) {
            if (page < IDENTITY_MAP_BYTES) continue;
            uint32_t phys = (uint32_t)page;
            if (!page_get_phys(kernel_pd, phys)) page_map(kernel_pd, phys, phys, PAGE_WRITE);
            if (page_get_phys(kernel_pd, phys) != phys) return false;
        }
        return true;
    }
    return false;
}

static uint32_t detect_memory_bytes(uint32_t mb_magic, uint32_t mb_info_addr) {
    if (mb_magic != 0x2BADB002u || mb_info_addr == 0)
        return 64u * 1024u * 1024u;
    struct multiboot_info *mb = (struct multiboot_info *)mb_info_addr;
    if ((mb->flags & (1u << 6)) && mb->mmap_length != 0) {
        uint32_t max_end = 0, offset = 0;
        struct multiboot_mmap_entry *entry;
        while ((entry = mmap_next(mb, &offset)) != NULL) {
            if (entry->type != 1 || entry->addr_high != 0 ||
                entry->addr_low >= MAX_PHYS_MEM_BYTES) continue;
            uint64_t size = ((uint64_t)entry->len_high << 32) | entry->len_low;
            uint64_t end = size > MAX_PHYS_MEM_BYTES - entry->addr_low ?
                           MAX_PHYS_MEM_BYTES : entry->addr_low + size;
            if (end > max_end) max_end = (uint32_t)end;
        }
        if (max_end) return max_end;
    }
    if (mb->flags & 1u) {
        uint64_t total = 0x100000ULL + (uint64_t)mb->mem_upper * 1024u;
        return total > MAX_PHYS_MEM_BYTES ? MAX_PHYS_MEM_BYTES : (uint32_t)total;
    }
    return 64u * 1024u * 1024u;
}

static void reserve_boot_info(struct multiboot_info *mb) {
    reserve_range((uint32_t)mb, (mb->flags & MB_INFO_ACPI_RSDP) ? sizeof(*mb) :
                                 offsetof(struct multiboot_info, acpi_rsdp));
    if (mb->flags & (1u << 6)) reserve_range(mb->mmap_addr, mb->mmap_length);
    if ((mb->flags & (1u << 2)) && mb->cmdline) reserve_range(mb->cmdline, 4096);
    if ((mb->flags & (1u << 3)) && mb->mods_count <= 64u &&
        mb->mods_addr && mb->mods_addr <= UINT32_MAX - mb->mods_count * 16u) {
        struct multiboot_module *mods = (struct multiboot_module *)mb->mods_addr;
        reserve_range(mb->mods_addr, mb->mods_count * sizeof(*mods));
        for (uint32_t i = 0; i < mb->mods_count; i++) {
            if (mods[i].mod_end > mods[i].mod_start)
                reserve_range(mods[i].mod_start, mods[i].mod_end - mods[i].mod_start);
        }
    }
}

void memory_init(uint32_t mb_magic, uint32_t mb_info_addr) {
    if (g_paging_ready) {
        return;
    }

    dbg_msg("mm", "initializing memory subsystem");
    dbg_kv("mm", "mb_magic", mb_magic);
    dbg_kv("mm", "mb_info", mb_info_addr);
    g_total_memory_bytes = detect_memory_bytes(mb_magic, mb_info_addr);
    if (g_total_memory_bytes > MAX_PHYS_MEM_BYTES) {
        g_total_memory_bytes = MAX_PHYS_MEM_BYTES;
    }
    g_total_memory_bytes = align_up_u32(g_total_memory_bytes, PAGE_SIZE);
    g_total_frames = g_total_memory_bytes / PAGE_SIZE;

    memset(g_frame_bitmap, 0xFF, sizeof(g_frame_bitmap));
    memset(g_page_directory, 0, sizeof(g_page_directory));
    memset(g_page_tables, 0, sizeof(g_page_tables));

    if (mb_magic == 0x2BADB002u && mb_info_addr != 0) {
        struct multiboot_info *mb = (struct multiboot_info *)mb_info_addr;

        if ((mb->flags & (1u << 6)) && mb->mmap_length != 0) {
            uint32_t offset = 0;
            struct multiboot_mmap_entry *entry;
            while ((entry = mmap_next(mb, &offset)) != NULL) {
                if (entry->type != 1 || entry->addr_high != 0 ||
                    entry->addr_low >= g_total_memory_bytes) continue;
                uint32_t start = entry->addr_low;
                uint64_t size = ((uint64_t)entry->len_high << 32) | entry->len_low;
                uint32_t clipped = size > g_total_memory_bytes - start ?
                                   g_total_memory_bytes - start : (uint32_t)size;
                free_range(start, clipped);
            }
        } else {
            free_range(0x00100000u, g_total_memory_bytes > 0x00100000u ? (g_total_memory_bytes - 0x00100000u) : 0);
        }
    } else {
        free_range(0x00100000u, g_total_memory_bytes > 0x00100000u ? (g_total_memory_bytes - 0x00100000u) : 0);
    }

    reserve_range(0x00000000u, 0x00100000u);
    if ((uint32_t)&kernel_end > 0x00100000u) {
        reserve_range(0x00100000u, (uint32_t)&kernel_end - 0x00100000u);
    }
    reserve_range(USER_PROGRAM_BASE, USER_SPACE_LIMIT - USER_PROGRAM_BASE);

    if (mb_magic == 0x2BADB002u && mb_info_addr)
        reserve_boot_info((struct multiboot_info *)mb_info_addr);

    /* Keep the initial allocatable pool separate from the address span,
     * which also contains firmware holes and permanently reserved pages. */
    for (uint32_t frame = 0; frame < g_total_frames; frame++)
        if (!test_frame(frame)) g_managed_frames++;

    /* Also map reserved loader data, including the boot rootfs. */
    identity_map_range(0x00000000u, IDENTITY_MAP_BYTES, PAGE_WRITE);

    /* Keep an early GOP console accessible across the paging transition.
     * Its linear framebuffer commonly lives outside the first 128 MiB that
     * we identity-map for ordinary RAM. */
    if (mb_magic == 0x2BADB002u && mb_info_addr != 0) {
        struct multiboot_info *mb = (struct multiboot_info *)mb_info_addr;
        if ((mb->flags & (1u << 12)) && mb->framebuffer_type != 2 &&
            mb->framebuffer_bpp == 32 &&
            mb->framebuffer_addr != 0 &&
            mb->framebuffer_addr < 0x100000000ULL) {
            uint64_t fb_size = (uint64_t)mb->framebuffer_pitch *
                               mb->framebuffer_height;
            uint64_t fb_end = mb->framebuffer_addr + fb_size;
            if (mb->framebuffer_width != 0 && mb->framebuffer_height != 0 &&
                mb->framebuffer_pitch >= mb->framebuffer_width * 4u &&
                fb_size != 0 && fb_size <= 256u * 1024u * 1024u &&
                fb_end >= mb->framebuffer_addr && fb_end <= 0x100000000ULL) {
                uint32_t fb_start = (uint32_t)mb->framebuffer_addr & 0xFFFFF000u;
                uint64_t map_end = (fb_end + 0xFFFu) & ~0xFFFULL;
                for (uint64_t addr = fb_start; addr < map_end; addr += PAGE_SIZE) {
                    page_map(kernel_pd, (uint32_t)addr, (uint32_t)addr, PAGE_WRITE);
                }
            }
        }
    }

    paging_mark_user_range(USER_PROGRAM_BASE, USER_PROGRAM_MAX_SIZE);
    paging_mark_user_range(USER_STACK_TOP - USER_STACK_SIZE, USER_STACK_SIZE);

    enable_paging();
    g_paging_ready = true;

    heap_init();

    dbg_kv("mm", "total_bytes", g_total_memory_bytes);
    dbg_kv("mm", "frames", g_total_frames);
}

uint32_t pmm_alloc_frame(void) {
    for (uint32_t frame = 0; frame < g_total_frames; frame++) {
        if (!test_frame(frame)) {
            set_frame(frame);
            dbg_debug_kv("mm", "alloc_frame", frame * PAGE_SIZE);
            return frame * PAGE_SIZE;
        }
    }
    dbg_msg("mm", "frame allocation failed");
    return 0;
}

void memory_get_stats(struct memory_stats *stats) {
    if (!stats) return;
    uint32_t free_frames = 0;
    for (uint32_t frame = 0; frame < g_total_frames; frame++)
        if (!test_frame(frame)) free_frames++;
    stats->total_bytes = g_managed_frames * PAGE_SIZE;
    stats->free_bytes = free_frames * PAGE_SIZE;
    stats->managed_limit_bytes = MAX_PHYS_MEM_BYTES;
    stats->heap_total_bytes = HEAP_SIZE;
    stats->heap_free_bytes = 0;
    size_t header_size = align_up(sizeof(heap_block_t), HEAP_ALIGN);
    for (heap_block_t *block = g_heap_head; block; block = block->next)
        if (block->free && block->size > header_size)
            stats->heap_free_bytes += block->size - header_size;
}

void pmm_free_frame(uint32_t phys_addr) {
    uint32_t frame = frame_index(phys_addr);
    if (frame < g_total_frames) {
        clear_frame(frame);
        dbg_debug_kv("mm", "free_frame", phys_addr);
    }
}

void paging_mark_user_range(uint32_t phys_addr, size_t size) {
    if (size == 0) {
        return;
    }

    uint32_t start = phys_addr & 0xFFFFF000u;
    uint32_t end = align_up_u32((uint32_t)(phys_addr + (uint32_t)size), PAGE_SIZE);

    for (uint32_t addr = start; addr < end; addr += PAGE_SIZE) {
        identity_map_page(addr, PAGE_WRITE | PAGE_USER);
    }
}

uint32_t *paging_create_user_directory(void) {
    uint32_t pd_phys = pmm_alloc_frame();
    uint32_t pt_phys;
    uint32_t *pd;
    uint32_t *pt;

    if (pd_phys == 0) {
        dbg_msg("mm", "user pd alloc failed");
        return 0;
    }

    pt_phys = pmm_alloc_frame();
    if (pt_phys == 0) {
        pmm_free_frame(pd_phys);
        dbg_msg("mm", "user pt alloc failed");
        return 0;
    }

    pd = (uint32_t *)pd_phys;
    pt = (uint32_t *)pt_phys;
    memcpy(pd, kernel_pd, PAGE_SIZE);
    memset(pt, 0, PAGE_SIZE);
    pd[USER_SPACE_PDE] = pt_phys | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
    return pd;
}

/* Each shared frame has one owner file plus at most one reference per
 * mapping. The 4 MiB user window and MAX_TASKS bound this below 65536. */
void pmm_ref_shared(uint32_t frame) {
    shared_refs[frame / PAGE_SIZE]++;
}

void pmm_unref_shared(uint32_t frame) {
    if (!--shared_refs[frame / PAGE_SIZE]) pmm_free_frame(frame);
}

bool paging_unmap_shared(uint32_t *pd, uint32_t addr, uint32_t pages) {
    if (!pd || pd == kernel_pd || addr < USER_PROGRAM_BASE || addr >= USER_STACK_TOP ||
        (addr & 4095u) || !pages || pages > (USER_STACK_TOP - addr) / PAGE_SIZE) return false;
    uint32_t *pt = (uint32_t *)(pd[USER_SPACE_PDE] & ~4095u);
    if (!pt) return false;
    pt += (addr >> 12) & 1023u;
    for (unsigned i = 0; i < pages; i++)
        if (!(pt[i] & PAGE_SHARED)) return false;
    for (unsigned i = 0; i < pages; i++) {
        pmm_unref_shared(pt[i] & ~4095u);
        pt[i] = 0;
        __asm__ volatile("invlpg (%0)" :: "r"(addr + i * PAGE_SIZE) : "memory");
    }
    return true;
}

static bool user_pde(unsigned index) {
    return index == USER_SPACE_PDE ||
           (index >= LINUX_BASE >> 22 && index < LINUX_LIMIT >> 22);
}

/* A kernel-owned table (e.g. an ACPI mapping) must never be modified,
 * copied into a private user table, or freed by the task. */
static bool private_table(uint32_t *pd, unsigned index) {
    return user_pde(index) && (pd[index] & PAGE_PRESENT) &&
           (pd[index] & ~4095u) != (kernel_pd[index] & ~4095u);
}

void paging_destroy_user_directory(uint32_t *pd) {
    if (!pd || pd == kernel_pd) return;
    for (unsigned index = USER_SPACE_PDE; index < LINUX_LIMIT >> 22; index++) {
        if (!private_table(pd, index)) continue;
        uint32_t *pt = (uint32_t *)(pd[index] & ~4095u);
        for (unsigned i = 0; i < 1024; i++) {
            if (!(pt[i] & PAGE_PRESENT)) continue;
            if (pt[i] & PAGE_SHARED) pmm_unref_shared(pt[i] & ~4095u);
            else pmm_free_frame(pt[i] & ~4095u);
        }
        pmm_free_frame((uint32_t)pt);
    }
    pmm_free_frame((uint32_t)pd);
}

uint32_t *paging_clone_user_directory(uint32_t *src) {
    if (!src || src == kernel_pd) return NULL;
    uint32_t *dst = paging_create_user_directory();
    if (!dst) return NULL;
    for (unsigned index = USER_SPACE_PDE; index < LINUX_LIMIT >> 22; index++) {
        if (!private_table(src, index)) continue;
        uint32_t *pt = (uint32_t *)(src[index] & ~4095u);
        for (unsigned i = 0; i < 1024; i++) {
            if (!(pt[i] & PAGE_PRESENT)) continue;
            uint32_t addr = (index << 22) | (i << 12);
            uint32_t frame = pt[i] & ~4095u;
            if (pt[i] & PAGE_SHARED) {
                pmm_ref_shared(frame);
            } else {
                uint32_t copy = pmm_alloc_frame();
                if (!copy) goto fail;
                memcpy((void *)copy, (const void *)frame, PAGE_SIZE);
                frame = copy;
            }
            if (!paging_map_user_page(dst, addr, frame)) {
                if (pt[i] & PAGE_SHARED) pmm_unref_shared(frame);
                else pmm_free_frame(frame);
                goto fail;
            }
            uint32_t *dst_pt = (uint32_t *)(dst[index] & ~4095u);
            dst_pt[i] = frame | (pt[i] & (PAGE_PRESENT | PAGE_USER | PAGE_WRITE | PAGE_SHARED));
        }
    }
    return dst;
fail:
    paging_destroy_user_directory(dst);
    return NULL;
}

void paging_switch_directory(uint32_t *pd) {
    if (pd == 0) {
        pd = kernel_pd;
    }
    load_page_directory(pd);
}

bool paging_map_user_page(uint32_t *pd, uint32_t vaddr, uint32_t paddr) {
    if (pd == 0) {
        return false;
    }
    unsigned index = vaddr >> 22;
    if (!user_pde(index) || ((vaddr | paddr) & 4095u)) return false;
    if (index != USER_SPACE_PDE && (pd == kernel_pd ||
        ((pd[index] & PAGE_PRESENT) && !private_table(pd, index)))) return false;
    page_map(pd, vaddr, paddr, PAGE_WRITE | PAGE_USER);
    return page_get_phys(pd, vaddr) == paddr;
}

static bool linux_pages(uint32_t *pd, uint32_t start, uint32_t end) {
    return pd && pd != kernel_pd && start >= LINUX_BASE && end <= LINUX_LIMIT &&
           start <= end && !((start | end) & 4095u);
}

void paging_linux_free(uint32_t *pd, uint32_t start, uint32_t end) {
    if (!linux_pages(pd, start, end)) return;
    for (uint32_t va = start; va < end; va += PAGE_SIZE) {
        unsigned index = va >> 22;
        if (!private_table(pd, index)) continue;
        uint32_t *pt = (uint32_t *)(pd[index] & ~4095u);
        uint32_t *entry = &pt[(va >> 12) & 1023];
        if (!(*entry & PAGE_PRESENT)) continue;
        pmm_free_frame(*entry & ~4095u);
        *entry = 0;
        __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory");
    }
}

bool paging_linux_protect(uint32_t *pd, uint32_t start, uint32_t end, bool writable) {
    if (!linux_pages(pd, start, end) || !paging_user_buffer(pd, start, end-start, false))
        return false;
    for (uint32_t va = start; va < end; va += PAGE_SIZE) {
        uint32_t *pt = (uint32_t *)(pd[va >> 22] & ~4095u);
        uint32_t *entry = &pt[(va >> 12) & 1023];
        if (writable) *entry |= PAGE_WRITE;
        else *entry &= ~PAGE_WRITE;
        __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory");
    }
    return true;
}

/* Commit a private mmap only after all data and page tables are ready.
 * MAP_FIXED may replace pages within the mmap area but never kernel tables. */
bool paging_linux_replace(uint32_t *pd, uint32_t start, uint32_t end,
                          const uint32_t *frames, bool writable) {
    if (!linux_pages(pd, start, end) || start < LINUX_MMAP_BASE || end > LINUX_INTERP_BASE)
        return false;
    for (unsigned i = start >> 22; i < (end + 0x3fffffu) >> 22; i++) {
        if (pd[i] & PAGE_PRESENT) {
            if (!private_table(pd, i)) return false;
        } else {
            uint32_t pt = pmm_alloc_frame();
            if (!pt) return false;
            memset((void *)pt, 0, PAGE_SIZE);
            pd[i] = pt | PAGE_PRESENT | PAGE_USER | PAGE_WRITE;
        }
    }
    for (uint32_t va = start; va < end; va += PAGE_SIZE) {
        uint32_t *pt = (uint32_t *)(pd[va >> 22] & ~4095u);
        uint32_t *pte = pt + ((va >> 12) & 1023);
        if (*pte & PAGE_PRESENT) pmm_free_frame(*pte & ~4095u);
        *pte = *frames++ | PAGE_PRESENT | PAGE_USER | (writable ? PAGE_WRITE : 0);
        __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory");
    }
    return true;
}

bool paging_linux_alloc(uint32_t *pd, uint32_t start, uint32_t end, bool writable) {
    if (!linux_pages(pd, start, end)) return false;
    uint32_t va;
    for (va = start; va < end; va += PAGE_SIZE) {
        if (page_get_phys(pd, va)) goto fail;
        uint32_t frame = pmm_alloc_frame();
        if (!frame) goto fail;
        if (!paging_map_user_page(pd, va, frame)) {
            pmm_free_frame(frame);
            goto fail;
        }
        memset((void *)frame, 0, PAGE_SIZE);
    }
    if (writable || start == end || paging_linux_protect(pd, start, end, false)) return true;
fail:
    paging_linux_free(pd, start, va);
    return false;
}

void *kmalloc(size_t size) {
    if (size == 0) {
        return NULL;
    }

    if (!g_heap_ready) {
        heap_init();
    }

    size_t aligned_size = align_up(size, HEAP_ALIGN);
    size_t header_size = align_up(sizeof(heap_block_t), HEAP_ALIGN);
    heap_block_t *cur = g_heap_head;

    while (cur) {
        if (cur->magic == BLOCK_MAGIC && cur->free && cur->size >= aligned_size + header_size) {
            split_block(cur, aligned_size);
            cur->free = 0;
            return block_payload(cur);
        }
        cur = cur->next;
    }

    return NULL;
}

void kfree(void *ptr) {
    if (!ptr) {
        return;
    }

    heap_block_t *block = payload_block(ptr);
    if (block->magic != BLOCK_MAGIC) {
        return;
    }

    block->free = 1;
    merge_with_next(block);
    if (block->prev && block->prev->free) {
        merge_with_next(block->prev);
    }
}

void *kcalloc(size_t count, size_t size) {
    if (count != 0 && size > ((size_t)-1) / count) {
        return NULL;
    }

    size_t total = count * size;
    uint8_t *ptr = (uint8_t *)kmalloc(total);
    if (!ptr) {
        return NULL;
    }
    memset(ptr, 0, total);
    return ptr;
}

void *krealloc(void *ptr, size_t size) {
    if (!ptr) {
        return kmalloc(size);
    }

    if (size == 0) {
        kfree(ptr);
        return NULL;
    }

    heap_block_t *block = payload_block(ptr);
    if (block->magic != BLOCK_MAGIC) {
        return NULL;
    }

    size_t old_size = block->size - align_up(sizeof(heap_block_t), HEAP_ALIGN);
    if (size <= old_size) {
        return ptr;
    }

    void *new_ptr = kmalloc(size);
    if (!new_ptr) {
        return NULL;
    }

    memcpy(new_ptr, ptr, old_size);
    kfree(ptr);
    return new_ptr;
}

void *memset(void *dst, int c, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    while (n--) {
        *p++ = (uint8_t)c;
    }
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) {
        *d++ = *s++;
    }
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    if (d == s || n == 0) {
        return dst;
    }

    if (d < s) {
        while (n--) {
            *d++ = *s++;
        }
    } else {
        d += n;
        s += n;
        while (n--) {
            *--d = *--s;
        }
    }

    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;

    while (n--) {
        if (*pa != *pb) {
            return (int)*pa - (int)*pb;
        }
        pa++;
        pb++;
    }

    return 0;
}

void *pmm_alloc_page(void) {
    return (void*)pmm_alloc_frame();
}

bool paging_user_buffer(uint32_t *pd, uint32_t address, uint32_t size, bool writable) {
    if (!pd || !size) return false;
    if (address >= LINUX_BASE) {
        if (address >= LINUX_LIMIT || size > LINUX_LIMIT - address) return false;
    } else if (address < USER_PROGRAM_BASE || address >= USER_STACK_TOP ||
               size > USER_STACK_TOP - address) return false;
    uint32_t required = PAGE_PRESENT | PAGE_USER | (writable ? PAGE_WRITE : 0);
    for (uint32_t page = address & ~0xFFFu; page < address + size; page += 4096) {
        uint32_t entry = pd[page >> 22];
        if ((entry & required) != required) return false;
        uint32_t *table = (uint32_t *)(entry & ~0xFFFu);
        if ((table[(page >> 12) & 1023] & required) != required) return false;
    }
    return true;
}

/* Check each page before reading it. The NUL can be the last mapped byte. */
int paging_user_strlen(uint32_t *pd, const char *s, uint32_t limit) {
    for (uint32_t i = 0; i < limit; i++) {
        uint32_t addr = (uint32_t)s + i;
        if ((!i || !(addr & (PAGE_SIZE - 1))) && !paging_user_buffer(pd, addr, 1, false))
            return -EFAULT;
        if (!s[i]) return (int)i;
    }
    return -E2BIG;
}

uint32_t page_get_phys(uint32_t *pd, uint32_t vaddr) {
    uint32_t pde = vaddr >> 22;
    uint32_t pte = (vaddr >> 12) & 0x3FF;
    if (!(pd[pde] & PAGE_PRESENT)) return 0;
    uint32_t *pt = (uint32_t*)(pd[pde] & 0xFFFFF000);
    if (!(pt[pte] & PAGE_PRESENT)) return 0;
    return (pt[pte] & 0xFFFFF000) | (vaddr & 0xFFF);
}

void page_map(uint32_t *pd, uint32_t vaddr, uint32_t paddr, uint32_t flags) {
    uint32_t pde = vaddr >> 22;
    uint32_t pte = (vaddr >> 12) & 0x3FF;
    
    if (!(pd[pde] & PAGE_PRESENT)) {
        uint32_t pt_phys = pmm_alloc_frame();
        if (!pt_phys) return;
        uint32_t *pt = (uint32_t*)pt_phys;
        memset(pt, 0, 4096);
        pd[pde] = pt_phys | flags | PAGE_PRESENT;
    }
    uint32_t *pt = (uint32_t*)(pd[pde] & 0xFFFFF000);
    pt[pte] = (paddr & 0xFFFFF000) | flags | PAGE_PRESENT;
}

uint32_t *kernel_pd = g_page_directory;

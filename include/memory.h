#ifndef MEMORY_H
#define MEMORY_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define PAGE_PRESENT  0x001u
#define PAGE_WRITE    0x002u
#define PAGE_USER     0x004u
#define PAGE_SHARED   0x200u  /* software PTE bit, reference-counted shared file */
#define PAGE_PWT      0x008u  /* Write-Through */
#define PAGE_PCD      0x010u  /* Cache Disable */
#ifdef AG_NATIVE64
#define PHYSICAL_ALIAS (2UL << 39)
#endif
#define IDENTITY_MAP_BYTES (128u * 1024u * 1024u)

/* 预留给用户态程序的固定地址区，便于当前内核直接加载执行 */
#define USER_PROGRAM_BASE 0x00800000u
#define USER_PROGRAM_MAX_SIZE (1024u * 1024u)
#define USER_STACK_TOP 0x00C00000u
#define USER_STACK_SIZE 0x00008000u

/* The Linux i386 window above the kernel identity map contains, in order,
 * the image and brk, private mappings, the ELF interpreter and the stack. */
#define LINUX_BASE       0x08000000u
#define LINUX_MMAP_BASE  0x0A000000u
#define LINUX_INTERP_BASE 0x0BC00000u
#define LINUX_LIMIT      0x0C000000u
#define LINUX_STACK_SIZE 0x00040000u

/* 信号处理跳板：固定映射的用户态页面（位于程序与栈之间的空隙），
   handler 返回后跳到这里执行 int 0x80 (SYS_SIGRETURN) 恢复现场。 */
#define USER_TRAMPOLINE_ADDR 0x00BF0000u

/* Project EFI shim extension following the standard Multiboot 1 fields. */
#define MB_INFO_ACPI_RSDP (1u << 31)

struct multiboot_info {
    uint32_t flags;
    uint32_t mem_lower;
    uint32_t mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;
    uint32_t mmap_addr;
    uint32_t drives_length;
    uint32_t drives_addr;
    uint32_t config_table;
    uint32_t boot_loader_name;
    uint32_t apm_table;
    uint32_t vbe_control_info;
    uint32_t vbe_mode_info;
    uint16_t vbe_mode;
    uint16_t vbe_interface_seg;
    uint16_t vbe_interface_off;
    uint16_t vbe_interface_len;
    uint64_t framebuffer_addr;
    uint32_t framebuffer_pitch;
    uint32_t framebuffer_width;
    uint32_t framebuffer_height;
    uint8_t  framebuffer_bpp;
    uint8_t  framebuffer_type;
    uint8_t  framebuffer_red_field_position;
    uint8_t  framebuffer_red_mask_size;
    uint8_t  framebuffer_green_field_position;
    uint8_t  framebuffer_green_mask_size;
    uint8_t  framebuffer_blue_field_position;
    uint8_t  framebuffer_blue_mask_size;
    uint8_t  acpi_rsdp[36];
    uint32_t ap_start_page; /* flag 30, EFI-reserved SIPI page */
} __attribute__((packed));

_Static_assert(offsetof(struct multiboot_info, acpi_rsdp) == 116, "RSDP handoff offset");

struct multiboot_module {
    uint32_t mod_start;
    uint32_t mod_end;
    uint32_t string;
    uint32_t reserved;
} __attribute__((packed));

struct multiboot_mmap_entry {
    uint32_t size;
    uint32_t addr_low;
    uint32_t addr_high;
    uint32_t len_low;
    uint32_t len_high;
    uint32_t type;
} __attribute__((packed));

void memory_init(uint32_t mb_magic, uint32_t mb_info_addr);
bool paging_map_acpi(struct multiboot_info *mb, uint64_t address, uint32_t length);
void *kmalloc(size_t size);
void *kcalloc(size_t count, size_t size);
void *krealloc(void *ptr, size_t size);
void kfree(void *ptr);

/* The allocator manages a bounded low-memory pool, not all installed RAM.
 * total_bytes excludes firmware, kernel, loader and boot-module reservations.
 * heap_free_bytes is the sum of immediately allocatable free-block payloads. */
struct memory_stats {
    uint32_t total_bytes;
    uint32_t free_bytes;
    uint32_t managed_limit_bytes;
    uint32_t heap_total_bytes;
    uint32_t heap_free_bytes;
};
void memory_get_stats(struct memory_stats *stats);

uint32_t pmm_alloc_frame(void);
void pmm_free_frame(uint32_t phys_addr);
void pmm_ref_shared(uint32_t frame);
void pmm_unref_shared(uint32_t frame);
bool paging_unmap_shared(uint32_t *pd, uint32_t addr, uint32_t pages);
void paging_mark_user_range(uint32_t phys_addr, size_t size);
uint32_t *paging_create_user_directory(void);
uint32_t *paging_clone_user_directory(uint32_t *src_pd);
void paging_destroy_user_directory(uint32_t *pd);
void paging_switch_directory(uint32_t *pd);
bool paging_map_user_page(uint32_t *pd, uint32_t vaddr, uint32_t paddr);
bool paging_linux_alloc(uint32_t *pd, uint32_t start, uint32_t end, bool writable);
void paging_linux_free(uint32_t *pd, uint32_t start, uint32_t end);
bool paging_linux_protect(uint32_t *pd, uint32_t start, uint32_t end, bool writable);
bool paging_linux_replace(uint32_t *pd, uint32_t start, uint32_t end,
                          const uint32_t *frames, bool writable);

void *pmm_alloc_page(void);
uint32_t page_get_phys(uint32_t *pd, uint32_t vaddr);
bool paging_user_buffer(uint32_t *pd, uint32_t address, uint32_t size, bool writable);
int paging_user_strlen(uint32_t *pd, const char *s, uint32_t limit);
void page_map(uint32_t *pd, uint32_t vaddr, uint32_t paddr, uint32_t flags);

extern uint32_t *kernel_pd;
#ifdef AG_NATIVE64
bool paging_map_mmio64(uint64_t base, uint64_t size);
#endif

void *memset(void *dst, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#endif

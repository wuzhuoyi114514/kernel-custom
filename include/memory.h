#ifndef MEMORY_H
#define MEMORY_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define PAGE_PRESENT  0x001u
#define PAGE_WRITE    0x002u
#define PAGE_USER     0x004u
#define PAGE_PWT      0x008u  /* Write-Through */
#define PAGE_PCD      0x010u  /* Cache Disable */

/* 预留给用户态程序的固定地址区，便于当前内核直接加载执行 */
#define USER_PROGRAM_BASE 0x00800000u
#define USER_PROGRAM_MAX_SIZE (1024u * 1024u)
#define USER_STACK_TOP 0x00C00000u
#define USER_STACK_SIZE 0x00001000u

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
void *kmalloc(size_t size);
void *kcalloc(size_t count, size_t size);
void *krealloc(void *ptr, size_t size);
void kfree(void *ptr);

uint32_t pmm_alloc_frame(void);
void pmm_free_frame(uint32_t phys_addr);
void paging_mark_user_range(uint32_t phys_addr, size_t size);
uint32_t *paging_create_user_directory(void);
void paging_destroy_user_directory(uint32_t *pd);
void paging_switch_directory(uint32_t *pd);
bool paging_map_user_page(uint32_t *pd, uint32_t vaddr, uint32_t paddr);

void *pmm_alloc_page(void);
uint32_t page_get_phys(uint32_t *pd, uint32_t vaddr);
void page_map(uint32_t *pd, uint32_t vaddr, uint32_t paddr, uint32_t flags);

extern uint32_t *kernel_pd;

void *memset(void *dst, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#endif

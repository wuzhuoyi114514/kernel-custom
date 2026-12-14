/* Anonymous fixed-size files for wl_shm. Each mapping holds the pages
 * independently of the descriptor, including across fork and exec. */
#include "task.h"
#include "memory.h"
#include <sys/mman.h>
#include <errno.h>

#define PAGE_BYTES 4096u
#define MAX_SIZE (1024u * 1024u)
struct shared_file {
    uint32_t size, count;
    uint32_t frames[];
};

void shared_file_close(struct shared_file *file) {
    while (file->count) pmm_unref_shared(file->frames[--file->count]);
    kfree(file);
}

int do_memfd_create(uint32_t size) {
    if (!current_task || !size || size > MAX_SIZE) return -EINVAL;
    unsigned pages = (size + PAGE_BYTES - 1) / PAGE_BYTES;
    file_t *f = kcalloc(1, sizeof(*f));
    if (!f) return -ENOMEM;
    struct shared_file *file = kcalloc(1, sizeof(*file) + pages * sizeof(uint32_t));
    if (!file) { kfree(f); return -ENOMEM; }
    file->size = size;
    f->used = true;
    f->flags = O_RDWR;
    f->shared = file;
    f->refcount = 1;
    for (unsigned i = 0; i < pages; i++) {
        uint32_t frame = pmm_alloc_frame();
        if (!frame) { file_put(f); return -ENOMEM; }
        memset((void *)frame, 0, PAGE_BYTES);
        pmm_ref_shared(frame);
        file->frames[file->count++] = frame;
    }
    int fd = fd_alloc(current_task->fd_table, f);
    file_put(f);
    return fd;
}

void *do_mmap(void *addr, uint32_t length, int prot, int flags, int fd, uint32_t offset) {
    file_t *f = current_task ? fd_get_file(current_task->fd_table, fd) : NULL;
    if (!f || !f->shared || addr || flags != MAP_SHARED || !length ||
        (prot != PROT_READ && prot != (PROT_READ | PROT_WRITE)) ||
        offset % PAGE_BYTES || offset >= f->shared->size || length > f->shared->size - offset)
        return MAP_FAILED;
    uint32_t *pd = current_task->page_directory;
    if (!pd || pd == kernel_pd) return MAP_FAILED;
    unsigned pages = (length + PAGE_BYTES - 1) / PAGE_BYTES, free_pages = 0;
    for (uint32_t va = USER_PROGRAM_BASE + USER_PROGRAM_MAX_SIZE;
         va < USER_TRAMPOLINE_ADDR; va += PAGE_BYTES) {
        free_pages = page_get_phys(pd, va) ? 0 : free_pages + 1;
        if (free_pages != pages) continue;
        uint32_t base = va - (pages - 1) * PAGE_BYTES;
        uint32_t bits = PAGE_USER | PAGE_SHARED | ((prot & PROT_WRITE) ? PAGE_WRITE : 0);
        for (unsigned i = 0; i < pages; i++) {
            uint32_t frame = f->shared->frames[offset / PAGE_BYTES + i];
            pmm_ref_shared(frame);
            page_map(pd, base + i * PAGE_BYTES, frame, bits);
        }
        return (void *)base;
    }
    return MAP_FAILED;
}

int do_munmap(void *addr, uint32_t length) {
    if (!current_task || !length || length > MAX_SIZE) return -EINVAL;
    unsigned pages = (length + PAGE_BYTES - 1) / PAGE_BYTES;
    return paging_unmap_shared(current_task->page_directory, (uint32_t)addr, pages) ? 0 : -EINVAL;
}

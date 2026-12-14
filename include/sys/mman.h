#ifndef _SYS_MMAN_H
#define _SYS_MMAN_H

#include <stdint.h>

#define PROT_READ   1
#define PROT_WRITE  2
#define PROT_EXEC   4
#define MAP_SHARED  1
#define MAP_PRIVATE 2
#define MAP_ANONYMOUS 4
#define MAP_FIXED   8

#define MAP_FAILED ((void *)-1)

#ifndef __KERNEL__
#include <syscall.h>

static inline void *mmap(void *addr, uint32_t length, int prot, int flags, int fd, uint32_t offset) {
    return sys_mmap(addr, length, prot, flags, fd, offset);
}

static inline int munmap(void *addr, uint32_t length) {
    return sys_munmap(addr, length);
}
#endif

#endif

/* Linux i386 int 0x80 ABI. Only explicitly translated calls can reach the
 * native dispatcher. In particular, syscall 1 is exit here and write there. */
#include "task.h"
#include "debug.h"
#include "errno.h"
#include "memory.h"
#include "procfs.h"
#include "string.h"
#include "syscall.h"
#include "sys/wait.h"
#include <sys/socket.h>

#define PAGE_BYTES 4096u
#define MAP_END LINUX_INTERP_BASE
#define AT_FDCWD (-100)
#define AT_EMPTY_PATH 0x1000u
#define LX_DIRECTORY 0x10000u

static bool user_buffer(uint32_t addr, uint32_t size, bool writable) {
    return paging_user_buffer(current_task->page_directory, addr, size, writable);
}

static int user_path(const char *path) {
    return paging_user_strlen(current_task->page_directory, path, 4096);
}

static uint32_t round_page(uint32_t n) {
    return (n + PAGE_BYTES - 1) & ~(PAGE_BYTES - 1);
}

static uint32_t linux_brk(uint32_t addr) {
    task_t *t = current_task;
    uint32_t old = t->linux32.brk;
    if (addr < t->linux32.brk_min || addr > LINUX_MMAP_BASE) return old;
    uint32_t from = round_page(old), to = round_page(addr);
    if (to > from && !paging_linux_alloc(t->page_directory, from, to, true)) return old;
    if (to < from) paging_linux_free(t->page_directory, to, from);
    t->linux32.brk = addr;
    return addr;
}

enum { LX_PRIVATE = 2, LX_FIXED = 0x10, LX_ANON = 0x20, LX_DENYWRITE = 0x800 };

static int linux_mmap(uint32_t addr, uint32_t length, uint32_t prot, uint32_t flags,
                      int fd, uint32_t page_offset) {
    if (!length || !prot || (prot & ~7u)) return -EINVAL;
    if ((flags & ~(LX_FIXED | LX_ANON | LX_DENYWRITE)) != LX_PRIVATE) return -ENOSYS;
    if (length > MAP_END - LINUX_MMAP_BASE) return -ENOMEM;
    length = round_page(length);
    file_t *file = NULL;
    if (!(flags & LX_ANON)) {
        file = fd_get_file(current_task->fd_table, fd);
        if (!file) return -EBADF;
        if ((file->flags & 3) == O_WRONLY) return -EACCES;
        if (file->node.type != VFS_TYPE_FILE || file->snapshot) return -ENODEV;
        if (page_offset > (UINT32_MAX - length) / PAGE_BYTES) return -EINVAL;
    }
    uint32_t *pd = current_task->page_directory;
    if (flags & LX_FIXED) {
        if ((addr & 4095) || addr < LINUX_MMAP_BASE || addr > MAP_END - length)
            return -EINVAL;
    } else {
        /* Non-fixed hints are optional. Use the first contiguous hole. */
        addr = LINUX_MMAP_BASE;
        for (uint32_t va = addr; va < addr + length; va += PAGE_BYTES) {
            if (page_get_phys(pd, va)) addr = va + PAGE_BYTES;
            if (addr > MAP_END - length) return -ENOMEM;
        }
        if (!file) return paging_linux_alloc(pd, addr, addr + length, prot & 2) ?
                          (int)addr : -ENOMEM;
    }

    /* The interpreter maps each shared object, then replaces subranges
     * with MAP_FIXED. Stage the pages to preserve the old map on failure. */
    uint32_t pages = length / PAGE_BYTES, count = 0;
    uint32_t *frames = kmalloc(pages * sizeof(*frames));
    if (!frames) return -ENOMEM;
    int result = -ENOMEM;
    while (count < pages) {
        uint32_t frame = pmm_alloc_frame();
        if (!frame) goto done;
        uint32_t offset = (page_offset + count) * PAGE_BYTES;
        frames[count++] = frame;
        memset((void *)frame, 0, PAGE_BYTES);
        if (!file || offset >= file->node.size) continue;
        uint32_t n = file->node.size - offset;
        if (n > PAGE_BYTES) n = PAGE_BYTES;
        if (vfs_read(&file->node, offset, n, (void *)frame) != (int)n) {
            result = -EIO;
            goto done;
        }
    }
    if (paging_linux_replace(pd, addr, addr + length, frames, prot & 2)) {
        count = 0;
        result = addr;
    }
done:
    while (count) pmm_free_frame(frames[--count]);
    kfree(frames);
    return result;
}

static int linux_munmap(uint32_t addr, uint32_t length) {
    if ((addr & 4095) || !length || addr < LINUX_MMAP_BASE || addr >= MAP_END ||
        length > MAP_END - addr) return -EINVAL;
    paging_linux_free(current_task->page_directory, addr, addr + round_page(length));
    return 0;
}

static int linux_mprotect(uint32_t addr, uint32_t length, uint32_t prot) {
    if ((addr & 4095) || !prot || (prot & ~7u)) return -EINVAL;
    if (!length) return 0;
    if (addr < LINUX_BASE || addr >= LINUX_LIMIT || length > LINUX_LIMIT - addr)
        return -ENOMEM;
    return paging_linux_protect(current_task->page_directory, addr,
                                addr + round_page(length), prot & 2) ? 0 : -ENOMEM;
}

static int set_thread_area(uint32_t addr) {
    /* A single flat data segment per process. glibc loads the selector
     * returned here into GS. do_schedule reinstalls its base on switches. */
    struct user_desc { int entry; uint32_t base, limit, flags; } *desc = (void *)addr;
    if (!user_buffer(addr, sizeof(*desc), true)) return -EFAULT;
    if ((desc->entry != -1 && desc->entry != 6) || desc->limit != 0xfffffu ||
        (desc->flags & 0x3fu) != 0x11u) return -EINVAL;
    current_task->linux32.tls = desc->base;
    gdt_set_tls(desc->base);
    desc->entry = 6;
    return 0;
}

/* File metadata must be marshalled to Linux's layouts. Our native stat has
 * different offsets, even for fields with the same width. */
struct linux_stat64 {
    uint64_t dev;
    uint32_t pad, ino32, mode, nlink, uid, gid;
    uint64_t rdev;
    uint32_t pad2;
    uint64_t size;
    uint32_t blksize;
    uint64_t blocks;
    uint32_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
    uint64_t ino;
};
struct linux_statx {
    uint32_t mask, blksize;
    uint64_t attributes;
    uint32_t nlink, uid, gid;
    uint16_t mode, pad;
    uint64_t ino, size, blocks, attributes_mask;
    struct { uint64_t sec; uint32_t nsec, pad; } atime, btime, ctime, mtime;
    uint8_t rest[128];
};
_Static_assert(sizeof(struct linux_stat64) == 96, "i386 stat64 layout");
_Static_assert(sizeof(struct linux_statx) == 256, "statx layout");

static int linux_stat(int dirfd, const char *path, uint32_t flags, uint32_t out, bool statx) {
    vfs_node_t node;
    if (!path && !(flags & AT_EMPTY_PATH)) return -EFAULT;
    if (path) {
        int len = user_path(path);
        if (len < 0) return len;
        if (!len && (flags & AT_EMPTY_PATH)) path = NULL;
    }
    if (path) {
        if (*path != '/' && dirfd != AT_FDCWD) return -ENOSYS;
        if (!vfs_resolve_path(path, &node)) return -ENOENT;
    } else if (dirfd == AT_FDCWD) {
        node = current_task->cwd_node;
    } else {
        file_t *file = fd_get_file(current_task->fd_table, dirfd);
        if (!file) return -EBADF;
        node = file->node;
        if (file->is_pipe) node.mode = 0010600;
    }
    if (node.type == VFS_TYPE_CHAR) node.mode = 0020666;
    uint32_t blocks = node.size / 512 + !!(node.size % 512);
    if (statx) {
        struct linux_statx *s = (void *)out;
        if (!user_buffer(out, sizeof(*s), true)) return -EFAULT;
        *s = (struct linux_statx){ .mask = 0x7ff, .mode = node.mode, .nlink = 1,
            .uid = node.uid, .gid = node.gid, .ino = node.internal_id, .size = node.size,
            .blksize = 1024, .blocks = blocks, .atime.sec = node.atime,
            .mtime.sec = node.mtime, .ctime.sec = node.ctime };
    } else {
        struct linux_stat64 *s = (void *)out;
        if (!user_buffer(out, sizeof(*s), true)) return -EFAULT;
        *s = (struct linux_stat64){ .mode = node.mode, .nlink = 1, .uid = node.uid,
            .gid = node.gid, .ino = node.internal_id, .ino32 = node.internal_id,
            .size = node.size, .blksize = 1024, .blocks = blocks, .atime = node.atime,
            .mtime = node.mtime, .ctime = node.ctime };
    }
    return 0;
}

static int linux_open(int dirfd, const char *path, uint32_t flags) {
    int len = user_path(path);
    if (len < 0) return len;
    if (!len) return -ENOENT;
    if (*path != '/' && dirfd != AT_FDCWD) return -ENOSYS;
    bool cloexec = flags & 0x80000u;
    flags &= ~(0x80000u | 0x8000u); /* O_CLOEXEC, O_LARGEFILE */
    if (flags & LX_DIRECTORY) {
        if (flags & (O_CREAT | O_TRUNC)) return -EINVAL;
        vfs_node_t node;
        if (!vfs_resolve_path(path, &node)) return -ENOENT;
        if (node.type != VFS_TYPE_DIR) return -ENOTDIR;
        flags &= ~(LX_DIRECTORY | 0x800u); /* opendir also uses O_NONBLOCK */
    }
    if ((flags & 3) == 3 || (flags & ~(3u | O_CREAT | O_EXCL | O_TRUNC | O_APPEND))) return -EINVAL;
    int fd = do_open(path, flags);
    if (fd == -EEXIST) return fd;
    if (fd >= 0) current_task->close_on_exec[fd] = cloexec;
    return fd >= 0 ? fd : (do_access(path, 0) ? -ENOENT : -EACCES);
}

static int linux_getdents64(int fd, uint32_t out, uint32_t size) {
    struct linux_dirent64 {
        uint64_t ino, offset;
        uint16_t length;
        uint8_t type;
        char name[];
    } __attribute__((packed));
    file_t *f = fd_get_file(current_task->fd_table, fd);
    if (!f) return -EBADF;
    if (f->node.type != VFS_TYPE_DIR) return -ENOTDIR;
    if (!size) return -EINVAL;
    if (!user_buffer(out, size, true)) return -EFAULT;
    uint32_t used = 0, cookie = f->offset;
    struct dirent de;
    while (vfs_readdir(&f->node, &cookie, &de)) {
        struct linux_dirent64 *record = (void *)(out + used);
        uint32_t n = strlen(de.d_name) + 1;
        uint32_t bytes = (sizeof(*record) + n + 7u) & ~7u;
        if (bytes > size - used) return used ? (int)used : -EINVAL;
        memset(record, 0, bytes);
        record->ino = de.d_ino;
        record->offset = cookie;
        record->length = bytes;
        /* ext2 encodes regular files/directories as 1/2, not DT_REG/DT_DIR. */
        record->type = de.d_type;
        if (!strcmp(f->node.fs->name, "ext2"))
            record->type = de.d_type == 1 ? 8 : de.d_type == 2 ? 4 : 0;
        memcpy(record->name, de.d_name, n);
        used += bytes;
        f->offset = cookie;
    }
    return used;
}

static int linux_writev(int fd, uint32_t addr, uint32_t count) {
    struct iovec32 { uint32_t base, length; } *vec = (void *)addr;
    file_t *f = fd_get_file(current_task->fd_table, fd);
    if (!f || (f->flags & 3) == O_RDONLY) return -EBADF;
    if (!count) return 0;
    if (count > 1024) return -EINVAL;
    if (!user_buffer(addr, count * sizeof(*vec), false)) return -EFAULT;
    /* One writev must remain one datagram. Scatter/gather on sockets is
     * not implemented, and cannot be simulated with repeated writes. */
    if (f->inet || f->socket) return -EOPNOTSUPP;
    int total = 0;
    for (unsigned i = 0; i < count; i++) {
        uint32_t length = vec[i].length;
        if (!length) continue;
        if (length > (unsigned)(INT32_MAX - total)) return total ? total : -EINVAL;
        if (!user_buffer(vec[i].base, length, false)) return total ? total : -EFAULT;
        const void *data = (void *)vec[i].base;
        int n = f->is_pipe ? pipe_write(f->pipe, data, length) : fd_write_data(f, data, length);
        if (n < 0) {
            if (total) return total;
            if (f->is_pipe) return f->pipe->read_closed ? -EPIPE : -EAGAIN;
            return -EIO;
        }
        total += n;
        if ((unsigned)n < length) break;
    }
    return total;
}

static int linux_limit(unsigned resource, uint32_t out, bool wide) {
    uint32_t value;
    switch (resource) {
    case 3: value = LINUX_STACK_SIZE; break; /* RLIMIT_STACK */
    case 7: value = FD_MAX; break;           /* RLIMIT_NOFILE */
    default: return -EINVAL;
    }
    if (!user_buffer(out, wide ? 16 : 8, true)) return -EFAULT;
    if (wide) {
        uint64_t *limit = (void *)out;
        limit[0] = limit[1] = value;
    } else {
        uint32_t *limit = (void *)out;
        limit[0] = limit[1] = value;
    }
    return 0;
}

static int linux_clock(uint32_t clock, uint32_t out, bool wide) {
    if (clock != 1) return -EINVAL; /* CLOCK_MONOTONIC */
    if (!user_buffer(out, wide ? 16 : 8, true)) return -EFAULT;
    uint32_t sec, ns;
    procfs_uptime(&sec, &ns);
    if (wide) {
        uint64_t *ts = (void *)out;
        ts[0] = sec;
        ts[1] = ns;
    } else {
        uint32_t *ts = (void *)out;
        ts[0] = sec;
        ts[1] = ns;
    }
    return 0;
}

/* Return a native operation only when it shares the argument layout and
 * needs the scheduler or the existing I/O continuations. All other paths
 * finish the call here, preserving every user register except EAX. */
unsigned linux_dispatch(struct syscall_regs *r) {
    uint32_t a = r->ebx, b = r->ecx, c = r->edx, d = r->esi, e = r->edi;
    int ret = -ENOSYS;
    switch (r->eax) {
    case 1: case 252: /* exit, exit_group */
        r->ebx &= 255;
        return SYS_EXIT;
    case 120: /* clone with fork semantics, SIGCHLD and private memory only */
        if (b || (a & ~(0x01000000u | 0x00200000u)) != 17u) break;
        if ((a & 0x01000000u) && !user_buffer(e, sizeof(uint32_t), true)) {
            ret = -EFAULT;
            break;
        }
        /* fall through */
    case 2:
        ret = do_fork(r);
        if (ret < 0) ret = -EAGAIN;
        break;
    case 3: case 4: { /* read, write */
        bool reading = r->eax == 3;
        file_t *f = fd_get_file(current_task->fd_table, a);
        if (!f || (f->flags & 3) == (reading ? O_WRONLY : O_RDONLY)) ret = -EBADF;
        else if (f->node.type == VFS_TYPE_DIR) ret = -EISDIR;
        else if (!c) ret = 0;
        else if (!user_buffer(b, c, reading)) ret = -EFAULT;
        else if (f->is_pipe && !reading && f->pipe->read_closed) ret = -EPIPE;
        else return reading ? SYS_READ : SYS_WRITE;
        break;
    }
    case 5: ret = linux_open(AT_FDCWD, (void *)a, b); break;
    case 6: ret = do_close(a) < 0 ? -EBADF : 0; break;
    case 7: case 114: /* waitpid, wait4 */
        if (r->eax == 114 && d) break; /* no rusage */
        if ((int)a < -1 || a == 0 || (c & ~WNOHANG)) ret = -EINVAL;
        else if (b && !user_buffer(b, sizeof(int), true)) ret = -EFAULT;
        else return SYS_WAITPID;
        break;
    case 10: return SYS_UNLINK;
    case 36: return SYS_SYNC;
    case 38: return SYS_RENAME;
    case 40: return SYS_RMDIR;
    case 11: return SYS_EXECVE;
    case 12: case 33: case 39: /* chdir, access, mkdir */
        ret = user_path((void *)a);
        if (ret < 0) break;
        if (r->eax == 12) ret = do_chdir((void *)a) < 0 ? -ENOENT : 0;
        else if (r->eax == 33) ret = do_access((void *)a, b) < 0 ? -ENOENT : 0;
        else ret = do_mkdir((void *)a) < 0 ? -EACCES : 0;
        break;
    case 19: case 140: { /* lseek and _llseek */
        file_t *f = fd_get_file(current_task->fd_table, a);
        bool wide = r->eax == 140;
        if (!f) { ret = -EBADF; break; }
        if (f->is_pipe || f->socket || f->inet || f->node.type == VFS_TYPE_CHAR) { ret = -ESPIPE; break; }
        if (wide && !user_buffer(d, 8, true)) { ret = -EFAULT; break; }
        uint32_t whence = wide ? e : c;
        uint32_t base = whence == 1 ? f->offset : whence == 2 ? f->node.size : 0;
        int64_t pos = wide ? (int64_t)(((uint64_t)b << 32) | c) : (int32_t)b;
        if (whence > 2 || pos < -(int64_t)base || pos > (int64_t)INT32_MAX - base) {
            ret = -EINVAL;
            break;
        }
        f->offset = (uint32_t)(pos + base);
        if (wide) *(uint64_t *)d = f->offset;
        ret = wide ? 0 : (int)f->offset;
        break;
    }
    case 20: case 224: ret = do_getpid(); break; /* getpid, gettid */
    case 24: case 47: case 49: case 50: /* old and new get[eu]id/get[eg]id */
    case 199: case 200: case 201: case 202: ret = 0; break;
    case 41: {
        file_t *f = fd_get_file(current_task->fd_table, a);
        if (!f) ret = -EBADF;
        else if ((ret = fd_alloc(current_task->fd_table, f)) < 0) ret = -EMFILE;
        break;
    }
    case 42: case 331: /* pipe, pipe2 */
        if (r->eax == 331 && b) ret = -EINVAL;
        else if (!user_buffer(a, 2 * sizeof(int), true)) ret = -EFAULT;
        else ret = do_pipe((void *)a) < 0 ? -EMFILE : 0;
        break;
    case 45: ret = linux_brk(a); break;
    case 54: ret = fd_get_file(current_task->fd_table, a) ? -ENOTTY : -EBADF; break;
    case 55: case 221: { /* fcntl, fcntl64 */
        file_t *f = fd_get_file(current_task->fd_table, a);
        if (!f) ret = -EBADF;
        else if (b == 1) ret = current_task->close_on_exec[a];  /* F_GETFD */
        else if (b == 2) { /* F_SETFD */
            current_task->close_on_exec[a] = c & 1;
            ret = 0;
        } else if (b == 3) ret = f->flags & (3u | O_APPEND | SOCK_NONBLOCK); /* F_GETFL */
        else if (b == 4 && f->inet) { /* F_SETFL */
            f->flags = (f->flags & ~SOCK_NONBLOCK) | (c & SOCK_NONBLOCK);
            ret = 0;
        }
        break;
    }
    case 63: ret = do_dup2(a, b) < 0 ? -EBADF : (int)b; break;
    case 64: ret = do_getppid(); break;
    case 90: { /* old mmap takes a pointer to all six arguments */
        const uint32_t *args = (void *)a;
        if (!user_buffer(a, 6 * sizeof(*args), false)) ret = -EFAULT;
        else if (args[5] & 4095) ret = -EINVAL;
        else ret = linux_mmap(args[0], args[1], args[2], args[3], args[4], args[5] >> 12);
        break;
    }
    case 91: ret = linux_munmap(a, b); break;
    case 102: ret = socket_call_user(a, b); break;
    case 359: case 361: case 362: case 363: case 364: case 365: case 366:
    case 367: case 368: case 369: case 371: case 373: {
        static const uint8_t ops[] = {
            SC_SOCKET, 0, SC_BIND, SC_CONNECT, SC_LISTEN, SC_ACCEPT4,
            SC_GETSOCKOPT, SC_SETSOCKOPT, SC_GETSOCKNAME, SC_GETPEERNAME,
            SC_SENDTO, 0, SC_RECVFROM, 0, SC_SHUTDOWN
        };
        uint32_t args[6] = {a, b, c, d, e, r->ebp};
        ret = socket_call(ops[r->eax - 359], args);
        break;
    }
    case 122: { /* uname */
        static const char name[6][65] = {"Linux", "akaos", "0.1", "AkaOS", "i386", ""};
        if (!user_buffer(a, sizeof(name), true)) ret = -EFAULT;
        else { memcpy((void *)a, name, sizeof(name)); ret = 0; }
        break;
    }
    case 125: ret = linux_mprotect(a, b, c); break;
    case 146: ret = linux_writev(a, b, c); break;
    case 158: r->eax = 0; return SYS_YIELD;
    case 183: { /* getcwd includes the trailing NUL in its byte count */
        uint32_t bytes = strlen(current_task->cwd_path) + 1;
        if (b < bytes) ret = -ERANGE;
        else if (!user_buffer(a, bytes, true)) ret = -EFAULT;
        else ret = do_getcwd((void *)a, b) + 1;
        break;
    }
    case 191: ret = linux_limit(a, b, false); break;
    case 192: ret = linux_mmap(a, b, c, d, e, r->ebp); break;
    case 195: case 196: ret = linux_stat(AT_FDCWD, (void *)a, 0, b, false); break;
    case 197: ret = a >= FD_MAX ? -EBADF : linux_stat(a, NULL, AT_EMPTY_PATH, b, false); break;
    case 220: ret = linux_getdents64(a, b, c); break;
    case 243: ret = set_thread_area(a); break;
    case 258: ret = do_getpid(); break; /* set_tid_address, single-threaded */
    case 265: case 403: ret = linux_clock(a, b, r->eax == 403); break;
    case 295: ret = linux_open(a, (void *)b, c); break;
    case 300: ret = linux_stat(a, (void *)b, d, c, false); break;
    case 340: /* read-only prlimit64 */
        if ((a == 0 || a == current_task->pid) && !c) ret = linux_limit(b, d, true);
        break;
    case 383: ret = linux_stat(a, (void *)b, c, e, true); break;
    default: dbg_debug_kv("linux32", "unsupported syscall", r->eax); break;
    }
    r->eax = (uint32_t)ret;
    return 0;
}

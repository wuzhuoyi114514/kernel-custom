#include "files.h"
#include "linux64.h"
#include <fs_runtime.h>
#include <keyboard.h>

#define AT_FDCWD (-100)
#define AT_EMPTY_PATH 0x1000
struct lx_stat {
    uint64_t dev, ino, links;
    unsigned mode, uid, gid, pad;
    uint64_t rdev, size, block, blocks, atime, ansec, mtime, mnsec, ctime, cnsec, unused[3];
};
struct lx_statx {
    unsigned mask, block;
    uint64_t attrs;
    unsigned links, uid, gid;
    uint16_t mode, pad;
    uint64_t ino, size, blocks, attrmask, atime, ansec, btime, bnsec, ctime, cnsec, mtime, mnsec;
    unsigned rmajor, rminor, major, minor;
    uint64_t unused[14];
};
_Static_assert(sizeof(struct lx_stat) == 144 && sizeof(struct lx_statx) == 256, "Linux stat");
static long metadata(struct task *t, int fd, uintptr_t name, uintptr_t out, unsigned flags,
                     bool extended) {
    struct process *p = t->proc;
    vfs_node_t node = {0};
    char path[PATH_LEN];
    int kind;
    if (name && !user_range(p->mm, name, 1, false)) return -EFAULT;
    if (!name || ((flags & AT_EMPTY_PATH) && !*(char *)name)) {
        if (fd == AT_FDCWD) {
            if (lookup(p, p->cwd, &node)) return -ENOENT;
            kind = DISK;
        } else {
            if ((unsigned)fd >= MAX_FD || !p->files[fd]) return -EBADF;
            struct file *f = p->files[fd];
            kind = f->kind;
            node = f->node;
            if (kind == DISK) fill(&node, node.internal_id);
        }
    } else {
        if (!path_at(p, fd, name, path)) return -ENOENT;
        if (!strcmp(path, "/proc/self/exe")) strcpy(path, p->name);
        kind = special(path);
        if (kind == DISK && lookup(p, path, &node)) return -ENOENT;
    }
    if (kind != DISK)
        node.mode = kind == REPORT     ? 0100444
                    : kind == PIPE     ? 0010600
                    : kind == PROC_DIR ? 0040555
                                       : 0020666;
    if (extended) {
        struct lx_statx st = {.mask = 0x7ff,
                              .block = 1024,
                              .links = 1,
                              .mode = node.mode, .uid = node.uid, .gid = node.gid,
                              .ino = node.internal_id,
                              .size = node.size,
                              .blocks = (node.size + 511) / 512,
                              .atime = node.atime,
                              .mtime = node.mtime,
                              .ctime = node.ctime,
                              .minor = kind + 1};
        if (!user_range(p->mm, out, sizeof(st), true)) return -EFAULT;
        memcpy((void *)out, &st, sizeof(st));
    } else {
        struct lx_stat st = {.dev = kind + 1,
                             .ino = node.internal_id,
                             .links = 1,
                             .mode = node.mode, .uid = node.uid, .gid = node.gid,
                             .size = node.size,
                             .block = 1024,
                             .blocks = (node.size + 511) / 512,
                             .atime = node.atime,
                             .mtime = node.mtime,
                             .ctime = node.ctime};
        if (!user_range(p->mm, out, sizeof(st), true)) return -EFAULT;
        memcpy((void *)out, &st, sizeof(st));
    }
    return 0;
}
/* Reuse native operations while preserving the registers needed to replay a
 * blocked SYSCALL. Only pass operations that don't change the task image. */
static long native(struct task *t, unsigned nr, uintptr_t a, uintptr_t b, uintptr_t c) {
    struct frame saved = t->regs;
    t->regs.rax = nr;
    t->regs.rbx = a;
    t->regs.rcx = b;
    t->regs.rdx = c;
    long ret = file_call(t);
    saved.rip = t->regs.rip;
    t->regs = saved;
    return ret;
}
static int read_dir(struct task *t, struct file *f, uintptr_t addr, size_t cap) {
    if (!f) return -EBADF;
    if (f->kind != DISK || f->node.type != VFS_TYPE_DIR) return -ENOTDIR;
    cap = MIN(cap, 65536UL);
    if (!user_range(t->proc->mm, addr, cap, true)) return -EFAULT;
    unsigned used = 0;
    struct dirent de;
    unsigned off = f->off;
    while (ext2_vfs_readdir(&f->node, &off, &de)) {
        struct {
            uint64_t ino, off;
            uint16_t len;
            uint8_t type;
            char name[256];
        } entry = {0};
        entry.ino = de.d_ino;
        entry.off = off;
        entry.type = de.d_type == 2 ? 4 : de.d_type == 1 ? 8 : 0;
        entry.len = (19 + strlen(de.d_name) + 1 + 7) & ~7;
        if (used + entry.len > cap) return used ? (int)used : -EINVAL;
        strcpy(entry.name, de.d_name);
        memcpy((void *)(addr + used), &entry, entry.len);
        used += entry.len;
        f->off = off;
    }
    return used;
}
static long ioctl_linux(struct task *t, struct file *f, unsigned cmd, uintptr_t ptr) {
    static struct {
        unsigned in, out, control, local;
        uint8_t line, cc[19];
        unsigned ispeed, ospeed;
    } term = {0x500, 5, 0xbf, 0x8a3b, 0, {3, 28, 127, 21, 4, 0, 1, 0, 17, 19, 26}, 38400, 38400};
    static int foreground = 1;
    if (!f) return -EBADF;
    struct mm *m = t->proc->mm;
    if (cmd == 0x541b) {
        if (!user_range(m, ptr, 4, true)) return -EFAULT;
        *(unsigned *)ptr = f->pipe ? f->pipe->size : (unsigned)keyboard_pending();
        return 0;
    }
    if (f->kind != TTY) return -ENOTTY;
    switch (cmd) {
    case 0x5401:
    case 0x5402:
    case 0x5403:
    case 0x5404:
    case 0x802c542a:
    case 0x402c542b:
    case 0x402c542c:
    case 0x402c542d: {
        /* TCGETS2/TCSETS2 add two speed fields to the legacy layout. */
        bool get = cmd == 0x5401 || cmd == 0x802c542a;
        size_t size = cmd <= 0x5404 ? 36 : sizeof(term);
        if (!user_range(m, ptr, size, get)) return -EFAULT;
        if (get)
            memcpy((void *)ptr, &term, size);
        else
            memcpy(&term, (void *)ptr, size);
        return 0;
    }
    case 0x540f:
    case 0x5410:
        if (!user_range(m, ptr, 4, cmd == 0x540f)) return -EFAULT;
        if (cmd == 0x540f)
            *(int *)ptr = foreground;
        else
            foreground = *(int *)ptr;
        return 0;
    case 0x5413: {
        uint16_t win[] = {25, 80, 0, 0};
        if (!user_range(m, ptr, sizeof(win), true)) return -EFAULT;
        memcpy((void *)ptr, win, sizeof(win));
        return 0;
    }
    default:
        return -ENOTTY;
    }
}
static long file_ops(struct task *t) {
    struct frame *r = &t->regs;
    struct process *p = t->proc;
    uintptr_t a = r->rdi, b = r->rsi, c = r->rdx, d = r->r10;
    unsigned fd = a;
    struct file *f = fd < MAX_FD ? p->files[fd] : NULL;
    char path[PATH_LEN];
    vfs_node_t node = {0};
    switch (r->rax) {
    case LX_socket: case LX_connect: case LX_accept: case LX_sendto: case LX_recvfrom:
    case LX_shutdown: case LX_bind: case LX_listen: case LX_setsockopt:
        return socket_call(t);
    case LX_open:
    case LX_openat:
    case LX_creat: {
        bool at = r->rax == LX_openat;
        unsigned flags = r->rax == LX_creat ? O_CREAT | O_WRONLY | O_TRUNC : at ? c : b;
        unsigned mode = r->rax == LX_creat ? b : at ? d : c;
        if (!path_at(p, at ? (int)a : AT_FDCWD, at ? b : a, path)) return -ENOENT;
        if (!strcmp(path, "/proc/self/exe")) strcpy(path, p->name);
        return open_file(p, path, flags, mode & ~p->umask);
    }
    case LX_close:
        return native(t, SYS_CLOSE, a, 0, 0);
    case LX_read:
    case LX_write:
        return f ? transfer(t, f, b, MIN(c, 65536UL), r->rax == LX_write) : -EBADF;
    case LX_pread64:
    case LX_pwrite64: {
        if (!f) return -EBADF;
        if (f->kind != DISK || d > INT32_MAX) return -ESPIPE;
        unsigned saved = f->off;
        f->off = d;
        int ret = transfer(t, f, b, MIN(c, 65536UL), r->rax == LX_pwrite64);
        f->off = saved;
        return ret;
    }
    case LX_readv:
    case LX_writev: {
        struct iovec {
            uintptr_t addr, len;
        } vec;
        if (!f) return -EBADF;
        if (c > 1024) return -EINVAL;
        if (!user_range(p->mm, b, c * sizeof(vec), false)) return -EFAULT;
        long done = 0;
        for (unsigned i = 0; i < c; i++) {
            memcpy(&vec, (void *)(b + i * sizeof(vec)), sizeof(vec));
            if (!vec.len) continue;
            int ret = transfer(t, f, vec.addr, MIN(vec.len, 65536UL), r->rax == LX_writev);
            if (ret <= 0) return done ? done : ret;
            done += ret;
            if ((size_t)ret < vec.len || f->pipe || f->kind == TTY) break;
        }
        return done;
    }
    case LX_lseek:
        if ((long)b < INT32_MIN || (long)b > INT32_MAX) return -EINVAL;
        return native(t, SYS_LSEEK, a, b, c);
    case LX_access:
    case LX_faccessat:
    case LX_faccessat2: {
        bool at = r->rax != LX_access;
        if (!path_at(p, at ? (int)a : AT_FDCWD, at ? b : a, path)) return -ENOENT;
        if (special(path) != DISK) return 0;
        if (lookup(p, path, &node)) return -ENOENT;
        return permitted(p, &node, at ? c : b) ? 0 : -EACCES;
    }
    case LX_stat:
    case LX_lstat:
        return metadata(t, AT_FDCWD, a, b, 0, false);
    case LX_fstat:
        return metadata(t, a, 0, b, 0, false);
    case LX_newfstatat:
        return metadata(t, a, b, c, d, false);
    case LX_statx:
        return metadata(t, a, b, r->r8, c, true);
    case LX_readlink:
    case LX_readlinkat: {
        bool at = r->rax == LX_readlinkat;
        if (!path_at(p, at ? (int)a : AT_FDCWD, at ? b : a, path)) return -ENOENT;
        if (strcmp(path, "/proc/self/exe")) return lookup(p, path, &node) ? -ENOENT : -EINVAL;
        size_t len = MIN((size_t)strlen(p->name), at ? d : c);
        if (!user_range(p->mm, at ? c : b, len, true)) return -EFAULT;
        memcpy((void *)(at ? c : b), p->name, len);
        return len;
    }
    case LX_getdents64:
        return read_dir(t, f, b, c);
    case LX_ioctl:
        return ioctl_linux(t, f, b, c);
    case LX_getcwd:
        return native(t, SYS_GETCWD, a, b, 0);
    case LX_chdir:
        return native(t, SYS_CHDIR, a, 0, 0);
    case LX_fchdir:
        if (!f) return -EBADF;
        if (f->node.type != VFS_TYPE_DIR) return -ENOTDIR;
        fill(&node, f->node.internal_id);
        if (!permitted(p, &node, 1)) return -EACCES;
        strcpy(p->cwd, f->path);
        return 0;
    case LX_mkdir:
        return native(t, SYS_MKDIR, a, b, 0);
    case LX_rmdir:
        return native(t, SYS_RMDIR, a, 0, 0);
    case LX_unlink:
        return native(t, SYS_UNLINK, a, 0, 0);
    case LX_unlinkat:
        if ((int)a != AT_FDCWD) return -EOPNOTSUPP;
        return native(t, c & 0x200 ? SYS_RMDIR : SYS_UNLINK, b, 0, 0);
    case LX_rename:
        return native(t, SYS_RENAME, a, b, 0);
    case LX_chmod:
    case LX_fchmod:
        if (r->rax == LX_chmod) {
            if (!path_from(p, a, path) || lookup(p, path, &node)) return -ENOENT;
        } else {
            if (!f || f->kind != DISK) return -EBADF;
            fill(&node, f->node.internal_id);
        }
        if (p->uid && p->uid != node.uid) return -1;
        return ext2_chmod(node.internal_id, b) ? 0 : -EIO;
    case LX_ftruncate: {
        if (!f || f->kind != DISK || !(f->flags & 3)) return -EBADF;
        fill(&f->node, f->node.internal_id);
        if (!b) return ext2_truncate(f->node.internal_id) ? 0 : -EIO;
        if (b < f->node.size || b > INT32_MAX) return -EOPNOTSUPP;
        uint8_t zero = 0;
        return b == f->node.size || ext2_write_file(f->node.internal_id, b - 1, 1, &zero) == 1
                   ? 0
                   : -EIO;
    }
    case LX_sync:
    case LX_fsync:
    case LX_fdatasync:
        return buffer_sync() ? 0 : -EIO;
    case LX_pipe:
    case LX_pipe2: {
        unsigned flags = r->rax == LX_pipe2 ? b : 0;
        if (flags & ~(O_NONBLOCK | O_CLOEXEC)) return -EINVAL;
        long ret = native(t, SYS_PIPE, a, 0, 0);
        if (!ret)
            for (int i = 0; i < 2; i++) {
                int n = ((int *)a)[i];
                if ((unsigned)n >= MAX_FD || !p->files[n]) return -EBADF;
                p->cloexec[n] = (flags & O_CLOEXEC) != 0;
                p->files[n]->flags |= flags & O_NONBLOCK;
            }
        return ret;
    }
    case LX_dup:
    case LX_dup2:
    case LX_dup3:
    case LX_fcntl: {
        if (!f) return -EBADF;
        int dst;
        bool clo = false;
        if (r->rax == LX_fcntl) {
            switch (b) {
            case 0:
            case 1030:
                if (c >= MAX_FD) return -EINVAL;
                dst = vacant(p, c);
                clo = b == 1030;
                break;
            case 1:
                return p->cloexec[fd];
            case 2:
                p->cloexec[fd] = (c & 1) != 0;
                return 0;
            case 3:
                return f->flags & ~(O_CREAT | O_TRUNC | O_EXCL);
            case 4:
                f->flags = (f->flags & ~(O_NONBLOCK | O_APPEND)) | (c & (O_NONBLOCK | O_APPEND));
                return 0;
            case 1032:
                return f->pipe ? PIPE_CAP : -EBADF;
            default:
                return -EINVAL;
            }
        } else if (r->rax == LX_dup)
            dst = vacant(p, 0);
        else {
            if (b >= MAX_FD) return -EBADF;
            if (r->rax == LX_dup3) {
                if (a == b || c & ~O_CLOEXEC) return -EINVAL;
                clo = (c & O_CLOEXEC) != 0;
            }
            if (a == b) return fd;
            dst = b;
        }
        if (dst < 0) return dst;
        long ret = native(t, SYS_DUP2, fd, dst, 0);
        if (ret >= 0) p->cloexec[dst] = clo;
        return ret;
    }
    case LX_poll:
    case LX_ppoll:
    case LX_select:
    case LX_pselect6:
    case LX_epoll_create:
    case LX_epoll_create1:
    case LX_epoll_ctl:
    case LX_epoll_wait:
    case LX_epoll_pwait:
    case LX_epoll_pwait2:
        return events(t);
    default:
        return -ENOSYS;
    }
}
long linux_file(struct task *t) {
    long ret = file_ops(t);
    if (ret >= 0 && (t->regs.rax == LX_chmod || t->regs.rax == LX_fchmod) && !buffer_sync())
        return -EIO;
    return ret;
}

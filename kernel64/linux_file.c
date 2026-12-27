#include "files.h"
#include "linux64.h"
#include <fs_runtime.h>
#include <keyboard.h>
#include <aka_wm.h>
#include <fb.h>
#include <fbcon.h>
#include <rtc.h>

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
    if (kind != DISK && kind != SHARED)
        node.mode = kind == REPORT     ? 0100444
                    : kind == USER_PCI ? 0020600
                    : kind == PIPE     ? 0010600
                    : kind == LOCAL    ? 0140600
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
/* Metadata updates keep the GNU tools working: glibc maps chmod to fchmodat,
 * chown to fchownat and touch/gzip/tar timestamps to utimensat. */
struct lx_timespec {
    int64_t sec, nsec;
};
#define UTIME_NOW 0x3fffffff
#define UTIME_OMIT 0x3ffffffe
static long change_owner(struct process *p, const vfs_node_t *node,
                         uint32_t uid, uint32_t gid) {
    if (p->uid && (p->uid != node->uid ||
                   (uid != 0xFFFFFFFFu && uid != node->uid) ||
                   (gid != 0xFFFFFFFFu && gid != node->gid && !in_group(p, gid))))
        return -EPERM;
    unsigned new_uid = uid == 0xFFFFFFFFu ? node->uid : uid;
    unsigned new_gid = gid == 0xFFFFFFFFu ? node->gid : gid;
    if (new_uid > 65534 || new_gid > 65534) return -EINVAL;
    unsigned mode = node->mode & 07777;
    if (node->type == VFS_TYPE_FILE && (uid != ~0u || gid != ~0u)) mode &= ~06000;
    return ext2_owner(node->internal_id, new_uid, new_gid, mode) ? 0 : -EIO;
}
static long change_times(struct process *p, const vfs_node_t *node, uintptr_t times) {
    if (p->uid && p->uid != node->uid) return -EPERM;
    unsigned atime = node->atime, mtime = node->mtime, now = rtc_get_epoch();
    if (times) {
        struct lx_timespec ts[2];
        if (!user_range(p->mm, times, sizeof ts, false)) return -EFAULT;
        memcpy(ts, (void *)times, sizeof ts);
        if (ts[0].nsec == UTIME_NOW) atime = now;
        else if (ts[0].nsec != UTIME_OMIT) {
            if (ts[0].sec < 0 || ts[0].sec > 0xFFFFFFFFll) return -EINVAL;
            atime = (unsigned)ts[0].sec;
        }
        if (ts[1].nsec == UTIME_NOW) mtime = now;
        else if (ts[1].nsec != UTIME_OMIT) {
            if (ts[1].sec < 0 || ts[1].sec > 0xFFFFFFFFll) return -EINVAL;
            mtime = (unsigned)ts[1].sec;
        }
    } else atime = mtime = now;
    return ext2_utime(node->internal_id, atime, mtime) ? 0 : -EIO;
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
    if (f->kind == USER_PCI) return user_pci_ioctl(t->proc, f, cmd, ptr);
    if (f->kind == PTY_MASTER || f->kind == PTY_SLAVE) return pty_ioctl(t, f, cmd, ptr);
    if (cmd == 0x541b) {
        if (!user_range(m, ptr, 4, true)) return -EFAULT;
        *(unsigned *)ptr = f->pipe ? f->pipe->size :
            display_active() ? 0 : (unsigned)keyboard_pending() + t->proc->tty_pending;
        return 0;
    }
    if (f->kind != TTY) return -ENOTTY;
    switch (cmd) {
    case AKA_WM_ACQUIRE: case AKA_WM_PRESENT: case AKA_WM_INPUT:
        return display_ioctl(t, f, cmd, ptr);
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
        if (cmd == 0x540f) {
            /* Native sh does not reclaim the console after a Linux shell exits. */
            bool live = false;
            for (unsigned i = 0; i < MAX_TASKS; i++)
                if (tasks[i] && tasks[i]->state != ZOMBIE && tasks[i]->proc->pgid == foreground)
                    live = true;
            if (!live) foreground = t->proc->pgid;
            *(int *)ptr = foreground;
        } else
            foreground = *(int *)ptr;
        return 0;
    case 0x5413: {
        uint16_t win[] = {25, 80, 0, 0};
        if (g_fb_ready) {
            win[0] = fb_get_height() / FBCON_FONT_H;
            win[1] = fb_get_width() / FBCON_FONT_W;
        }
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
    case LX_signalfd:
    case LX_signalfd4:
    case LX_timerfd_create:
    case LX_timerfd_settime:
    case LX_timerfd_gettime:
        return source_op(t, f);
    case LX_eventfd2: {
        if (b & ~(O_NONBLOCK | O_CLOEXEC | 1u)) return -EINVAL;
        int n = vacant(p, 0);
        if (n < 0) return n;
        struct file *ev = new_file(EVENTFD, O_RDWR | (b & O_NONBLOCK));
        if (!ev) return -ENOMEM;
        ev->counter = (unsigned)a;
        ev->semaphore = b & 1;
        p->files[n] = ev;
        p->cloexec[n] = !!(b & O_CLOEXEC);
        return n;
    }
    case LX_memfd_create: case LX_socketpair:
    case LX_sendmsg: case LX_recvmsg:
        return linux_local(t);
    case LX_getsockname: case LX_getpeername: case LX_getsockopt: case LX_accept4:
    case LX_socket: case LX_connect: case LX_accept: case LX_sendto: case LX_recvfrom:
    case LX_shutdown: case LX_bind: case LX_listen: case LX_setsockopt:
        if (r->rax == LX_socket ? a == 1 : f && f->kind == LOCAL) return linux_local(t);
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
        if ((f->kind != DISK && f->kind != SHARED) || d > INT32_MAX) return -ESPIPE;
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
        if (f && f->kind == SHARED) {
            int64_t off = (int64_t)b + (c == 0 ? 0 : c == 1 ? f->off : c == 2 ? f->node.size : 0);
            if (c > 2 || off < 0 || off > INT32_MAX) return -EINVAL;
            return f->off = off;
        }
        return native(t, SYS_LSEEK, a, b, c);
    case LX_access:
    case LX_faccessat:
    case LX_faccessat2: {
        bool at = r->rax != LX_access;
        unsigned flags = r->rax == LX_faccessat2 ? d : 0;
        if (flags & ~0x300u) return -EINVAL;
        unsigned mode = at ? c : b;
        if (mode & ~7u) return -EINVAL;
        bool real = !(flags & 0x200);
        if (!path_at(p, at ? (int)a : AT_FDCWD, at ? b : a, path)) return -ENOENT;
        int kind = special(path);
        if (kind == USER_PCI && ((mode & 1) || (mode && (real ? p->ruid : p->uid))))
            return -EACCES;
        if (kind != DISK) return 0;
        int err = lookup_ids(p, path, &node, real);
        if (err) return err;
        return permitted_ids(p, &node, mode, real) ? 0 : -EACCES;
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
        /* realpath walks the virtual parent directories with readlink. */
        const char *target = p->name;
        if (!strncmp(path, "/proc/self/fd/", 14)) {
            const char *digit = path + 14;
            if (!*digit) return -ENOENT;
            unsigned fd = 0;
            for (; *digit; digit++) {
                if (*digit < '0' || *digit > '9') return -ENOENT;
                fd = fd * 10 + (*digit - '0');
                if (fd >= MAX_FD) return -ENOENT;
            }
            struct file *file = p->files[fd];
            if (!file || !file->path[0]) return -ENOENT;
            target = file->path;
        } else if (strcmp(path, "/proc/self/exe")) {
            if (!strcmp(path, "/proc/self") || !strcmp(path, "/proc/self/fd") ||
                special(path) != DISK) return -EINVAL;
            int err = lookup(p, path, &node);
            return err ? err : -EINVAL;
        }
        if (!(at ? d : c)) return -EINVAL;
        size_t len = MIN((size_t)strlen(target), at ? d : c);
        if (!user_range(p->mm, at ? c : b, len, true)) return -EFAULT;
        memcpy((void *)(at ? c : b), target, len);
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
        if (!path_at(p, (int)a, b, path)) return -ENOENT;
        return remove_path(p, path, (c & 0x200) != 0);
    case LX_rename:
        return native(t, SYS_RENAME, a, b, 0);
    case LX_chmod:
    case LX_fchmod:
    case LX_fchmodat: {
        unsigned mode;
        if (r->rax == LX_fchmodat) {
            if (!path_at(p, (int)a, b, path)) return -ENOENT;
            if (lookup(p, path, &node)) return -ENOENT;
            mode = c;
        } else if (r->rax == LX_chmod) {
            if (!path_from(p, a, path) || lookup(p, path, &node)) return -ENOENT;
            mode = b;
        } else {
            if (!f || f->kind != DISK) return -EBADF;
            fill(&node, f->node.internal_id);
            mode = b;
        }
        if (p->uid && p->uid != node.uid) return -EPERM;
        if (p->uid && !in_group(p, node.gid)) mode &= ~02000;
        if ((mode & 06000) && file_mapped(node.internal_id)) return -EBUSY;
        return ext2_chmod(node.internal_id, mode) ? 0 : -EIO;
    }
    case LX_chown:
    case LX_lchown:
    case LX_fchown:
    case LX_fchownat: {
        uint32_t uid, gid;
        if (r->rax == LX_fchownat) {
            if (!path_at(p, (int)a, b, path)) return -ENOENT;
            if (lookup(p, path, &node)) return -ENOENT;
            uid = (uint32_t)c; gid = (uint32_t)d;
        } else if (r->rax == LX_fchown) {
            if (!f || f->kind != DISK) return -EBADF;
            fill(&node, f->node.internal_id);
            uid = (uint32_t)b; gid = (uint32_t)c;
        } else {
            if (!path_from(p, a, path) || lookup(p, path, &node)) return -ENOENT;
            uid = (uint32_t)b; gid = (uint32_t)c;
        }
        return change_owner(p, &node, uid, gid);
    }
    case LX_utimensat: {
        if (!b) {
            if ((unsigned)a >= MAX_FD || !p->files[(unsigned)a]) return -EBADF;
            struct file *target = p->files[(unsigned)a];
            if (target->kind != DISK) return -EINVAL;
            fill(&node, target->node.internal_id);
        } else {
            if (d & ~0x100u) return -EINVAL;
            if (!path_at(p, (int)a, b, path)) return -ENOENT;
            if (lookup(p, path, &node)) return -ENOENT;
        }
        return change_times(p, &node, c);
    }
    case LX_ftruncate: {
        if ((int64_t)b < 0) return -EINVAL;
        if (f && f->kind == SHARED) return shared_resize(f, b);
        if (!f || f->kind != DISK || !(f->flags & 3)) return -EBADF;
        fill(&f->node, f->node.internal_id);
        if (b != f->node.size && file_mapped(f->node.internal_id)) return -EBUSY;
        if (!clear_setid(p, &f->node)) return -EIO;
        if (b > INT32_MAX) return -EFBIG;
        return ext2_resize(f->node.internal_id, b) ? 0 : -EFBIG;
    }
    case LX_fallocate:
        if (!f) return -EBADF;
        if (f->kind != SHARED || b) return -EOPNOTSUPP;
        if ((int64_t)c < 0 || !d || d > UINT32_MAX || c > UINT32_MAX - d) return -EINVAL;
        return c + d > f->node.size ? shared_resize(f, c + d) : 0;
    case LX_fsync:
    case LX_fdatasync:
        if (!f) return -EBADF;
        if (f->kind == SHARED) return 0;
        if (f->kind != DISK) return -EINVAL;
        /* fall through */
    case LX_sync:
        return flush_mappings(r->rax == LX_sync ? 0 : f->node.internal_id, false) && buffer_sync() ? 0 : -EIO;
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
    case LX_flock:
        return f ? flock_op(t, f, b) : -EBADF;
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
            case 5: case 6: case 7:
                return record_lock(t, f, b, c);
            case 1032:
                return f->pipe ? PIPE_CAP : -EBADF;
            case 1034:
                return f->kind == SHARED ? (long)f->seals : -EINVAL;
            case 1033:
                if (f->kind != SHARED || (c & ~15u)) return -EINVAL;
                if (f->seals & 1) return -EPERM;
                if ((c & 8) && !(f->seals & 8)) {
                    /* Existing mappings pin these pages. Refuse sealing until
                       they are gone, including mappings that could gain write. */
                    for (size_t i = 0; i < UP(f->node.size) / PAGE; i++)
                        if (page_refs(f->pages[i]) > 1) return -EBUSY;
                }
                f->seals |= c;
                return 0;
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

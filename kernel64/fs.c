/* Native 64-bit file descriptions. The ext2 module stays mapped in the
 * supervisor region. Calls into the shared ext2 implementation hold the lock. */
#include "files.h"
#include <fs_runtime.h>
#include <fcntl.h>
#include <keyboard.h>
#include <fbcon.h>

#include <disk.h>
#include <net.h>

struct ext2_group_desc *fs_gdt;
struct ext2_superblock *g_sb;
void fs_start(struct multiboot_info *mb, int drive) {
    /* Statically linked below 4 GiB, as are the block cache's DMA buffers. */
    static _Alignas(1024) uint8_t super[1024], groups[1024];
    g_sb = (void *)super;
    fs_gdt = (void *)groups;
    if (!disk_boot_module_init(0x2badb002, (uintptr_t)mb)) panic64("missing ext2 module");
    if (drive >= 0 && drive < 2 && !disk_ahci_init()) drive = -1;
    if (!probe_ext2_partition(drive, g_sb)) panic64("no usable ext2 root");
    fs_init(g_sb);
    read_fs_block(2, groups);
    print("ext2 root %s %u KiB\n", g_root_drive == DISK_BOOT_DRIVE ? "module" :
          g_root_drive == DISK_NVME ? "NVMe" : g_root_drive == DISK_USB ? "USB" : "SATA",
          (uint64_t)g_sb->s_blocks_count);
}

bool path_from(struct process *p, uintptr_t arg, char *path) {
    return path_at(p, -100, arg, path);
}
bool path_at(struct process *p, int dirfd, uintptr_t arg, char *path) {
    char input[PATH_LEN];
    if (!user_string(p->mm, arg, input, sizeof(input)) || !input[0]) return false;
    const char *base = p->cwd;
    if (input[0] != '/' && dirfd != -100) {
        if ((unsigned)dirfd >= MAX_FD || !p->files[dirfd] ||
            p->files[dirfd]->node.type != VFS_TYPE_DIR)
            return false;
        base = p->files[dirfd]->path;
    }
    strcpy(path, input[0] == '/' ? "/" : base);
    char *s = input;
    while (*s) {
        while (*s == '/')
            s++;
        char *start = s;
        while (*s && *s != '/')
            s++;
        if (*s) *s++ = 0;
        if (!*start || !strcmp(start, ".")) continue;
        int n = strlen(path);
        if (!strcmp(start, "..")) {
            while (n > 1 && path[n - 1] != '/')
                n--;
            path[n > 1 ? n - 1 : 1] = 0;
            continue;
        }
        if (strlen(start) > VFS_NAME_MAX || n + (n > 1) + strlen(start) >= PATH_LEN) return false;
        if (n > 1) path[n++] = '/';
        strcpy(path + n, start);
    }
    return true;
}
void fill(vfs_node_t *node, unsigned ino) {
    struct ext2_inode inode = {0};
    read_inode(ino, g_sb, fs_gdt, &inode);
    node->type = (inode.i_mode & EXT2_S_IFMT) == EXT2_S_IFDIR ? VFS_TYPE_DIR : VFS_TYPE_FILE;
    node->size = inode.i_size;
    node->mode = inode.i_mode;
    node->uid = inode.i_uid;
    node->gid = inode.i_gid;
    node->mtime = inode.i_mtime;
    node->atime = inode.i_atime;
    node->ctime = inode.i_ctime;
    node->internal_id = ino;
}
bool permitted(struct process *p, const vfs_node_t *node, unsigned mask) {
    if (mask & ~7u) return false;
    if (!p->uid) return !(mask & 1) || node->type == VFS_TYPE_DIR || (node->mode & 0111);
    unsigned shift = p->uid == node->uid ? 6 : p->gid == node->gid ? 3 : 0;
    return ((node->mode >> shift) & mask) == mask;
}
static bool removable(struct process *p, const vfs_node_t *dir, const vfs_node_t *node) {
    return permitted(p, dir, 3) && (!(dir->mode & 01000) || !p->uid ||
           p->uid == dir->uid || !node || p->uid == node->uid);
}
int lookup(struct process *p, const char *path, vfs_node_t *node) {
    if (*path != '/') return -ENOENT;
    unsigned ino = 2;
    while (*path) {
        while (*path == '/')
            path++;
        if (!*path) break;
        char name[VFS_NAME_MAX + 1];
        unsigned i = 0;
        while (*path && *path != '/') {
            if (i >= VFS_NAME_MAX) return -ENOENT;
            name[i++] = *path++;
        }
        name[i] = 0;
        if (p->uid) {
            vfs_node_t dir;
            fill(&dir, ino);
            if (dir.type != VFS_TYPE_DIR) return -ENOTDIR;
            if (!permitted(p, &dir, 1)) return -EACCES;
        }
        ino = ext2_lookup(ino, name);
        if (!ino) return -ENOENT;
    }
    fill(node, ino);
    return 0;
}
static const char *parent(struct process *p, char *path, vfs_node_t *dir) {
    int n = strlen(path);
    while (n && path[n - 1] != '/')
        n--;
    if (!n || !path[n]) return NULL;
    path[n - 1] = 0;
    int result = lookup(p, n == 1 ? "/" : path, dir);
    path[n - 1] = '/';
    return result || dir->type != VFS_TYPE_DIR ? NULL : path + n;
}

static const char *const reports[] = {"version", "meminfo", "uptime", "tasks", "cmdline",
                                      "mounts",  "cpuinfo", "vmstat", "input", "net"};
int special(const char *path) {
    if (!strcmp(path, "/dev/tty") || !strcmp(path, "/dev/console")) return TTY;
    if (!strcmp(path, "/dev/dsp") && audio_present()) return AUDIO;
    if (!strcmp(path, "/dev/ttyS1")) return UART2;
    if (!strcmp(path, "/dev/null")) return SINK;
    if (!strcmp(path, "/dev/zero")) return ZERO;
    if (!strcmp(path, "/proc")) return PROC_DIR;
    if (!strncmp(path, "/proc/", 6)) {
        for (unsigned i = 0; i < COUNT(reports); i++)
            if (!strcmp(path + 6, reports[i])) return REPORT;
    }
    return DISK;
}
struct file *new_file(enum kind kind, unsigned flags) {
    struct file *f = kcalloc(1, sizeof(*f));
    if (f) {
        f->kind = kind;
        f->flags = flags;
        f->refs = 1;
    }
    return f;
}
void file_init(struct process *p) {
    for (int i = 0; i < 3; i++)
        if (!(p->files[i] = new_file(TTY, i ? O_WRONLY : O_RDONLY))) panic64("console fd");
}
void file_inherit(struct process *p, struct process *src) {
    memcpy(p->cloexec, src->cloexec, sizeof(p->cloexec));
    for (int i = 0; i < MAX_FD; i++)
        if ((p->files[i] = src->files[i])) p->files[i]->refs++;
}
void drop(struct file *f) {
    if (!f || --f->refs) return;
    forget_watches(f);
    local_close(f->local);
    if (f->pages) {
        for (unsigned i=0;i<f->node.size;i+=PAGE) page_put(f->pages[i/PAGE]);
        kfree(f->pages);
    }
    if (f->kind == UART2) uart_close();
    if (f->socket) net_close(f->socket);
    if (f->pipe) {
        struct pipe_buf *q = f->pipe;
        if ((f->flags & 3) == O_RDONLY)
            q->readers--;
        else
            q->writers--;
        wake(WAIT_PIPE, q);
        wake(WAIT_EVENT, NULL);
        if (!q->readers && !q->writers) kfree(q);
    }
    kfree(f->report);
    kfree(f);
}
void file_exec(struct process *p) {
    for (unsigned i = 0; i < MAX_FD; i++)
        if (p->cloexec[i]) {
            drop(p->files[i]);
            p->files[i] = NULL;
            p->cloexec[i] = false;
        }
}
int file_mapping(struct process *p, unsigned fd, vfs_node_t *node) {
    struct file *f = fd < MAX_FD ? p->files[fd] : NULL;
    if (!f || (f->flags & 3) == O_WRONLY) return -EBADF;
    if (f->kind != DISK || f->node.type != VFS_TYPE_FILE) return -ENODEV;
    fill(node, f->node.internal_id);
    return 0;
}
void file_release(struct process *p) {
    for (unsigned i = 0; i < MAX_FD; i++) {
        drop(p->files[i]);
        p->files[i] = NULL;
    }
}
int vacant(struct process *p, unsigned start) {
    for (unsigned i = start; i < MAX_FD; i++)
        if (!p->files[i]) return i;
    return -EMFILE;
}
int open_file(struct process *p, char *path, unsigned flags, unsigned mode) {
    if ((flags & 3) == 3) return -EINVAL;
    int fd = vacant(p, 0);
    if (fd < 0) return fd;
    int kind = special(path);
    struct file *f = new_file(kind, flags);
    if (!f) return -ENOMEM;
    int err = flags & O_CREAT ? -EROFS : -ENOENT;
    if (kind == UART2 && (p->uid || !uart_open())) {
        kfree(f);
        return p->uid ? -EACCES : -ENODEV;
    }
    strcpy(f->path, path);
    if (kind == DISK) {
        if (!strncmp(path, "/proc/", 6) || !strncmp(path, "/dev/", 5)) goto fail;
        if ((flags & O_DIRECTORY) && (flags & O_CREAT)) {
            err = -EINVAL;
            goto fail;
        }
        err = lookup(p, path, &f->node);
        if (err) {
            vfs_node_t dir;
            const char *name = parent(p, path, &dir);
            if (err != -ENOENT || !(flags & O_CREAT) || !name) goto fail;
            if (!permitted(p, &dir, 3)) { err = -EACCES; goto fail; }
            unsigned ino = ext2_create(dir.internal_id, name);
            if (!ino) {
                err = -ENOSPC;
                goto fail;
            }
            if (!ext2_owner(ino, p->uid, p->gid, mode & ~p->umask)) { err = -EIO; goto fail; }
            fill(&f->node, ino);
        } else if ((flags & (O_EXCL | O_CREAT)) == (O_EXCL | O_CREAT)) {
            err = -EEXIST;
            goto fail;
        } else if (!permitted(p, &f->node, (flags & 3) == O_RDWR ? 6 : (flags & 3) ? 2 : 4)) {
            err = -EACCES;
            goto fail;
        }
        if ((flags & O_DIRECTORY) && f->node.type != VFS_TYPE_DIR) {
            err = -ENOTDIR;
            goto fail;
        }
        if (f->node.type == VFS_TYPE_DIR && (flags & 3)) {
            err = -EISDIR;
            goto fail;
        }
        if ((flags & O_TRUNC) && (flags & 3) && !ext2_truncate(f->node.internal_id)) {
            err = -EIO;
            goto fail;
        }
    } else if (kind == REPORT || kind == PROC_DIR) {
        if (flags & 3) {
            err = -EROFS;
            goto fail;
        }
        if (kind == REPORT) {
            size_t cap = 16384;
            f->report = kmalloc(cap);
            if (!f->report) {
                err = -ENOMEM;
                goto fail;
            }
            f->node.size = proc_report(f->report, cap, path + 6);
        }
    }
    p->cloexec[fd] = (flags & O_CLOEXEC) != 0;
    f->flags &= ~O_CLOEXEC;
    p->files[fd] = f;
    return fd;
fail:
    drop(f);
    return err;
}
static long pipe_create(struct process *p, uintptr_t ptr) {
    int fd[2];
    if (!user_range(p->mm, ptr, sizeof(fd), true)) return -EFAULT;
    if ((fd[0] = vacant(p, 0)) < 0 || (fd[1] = vacant(p, fd[0] + 1)) < 0) return -EMFILE;
    struct pipe_buf *q = kcalloc(1, sizeof(*q));
    struct file *in = new_file(PIPE, O_RDONLY), *out = new_file(PIPE, O_WRONLY);
    if (!q || !in || !out) {
        kfree(q);
        drop(in);
        drop(out);
        return -ENOMEM;
    }
    q->readers = q->writers = 1;
    in->pipe = out->pipe = q;
    p->cloexec[fd[0]] = p->cloexec[fd[1]] = false;
    p->files[fd[0]] = in;
    p->files[fd[1]] = out;
    memcpy((void *)ptr, fd, sizeof(fd));
    return 0;
}
static int pipe_io(struct task *t, struct pipe_buf *q, uint8_t *buf, unsigned n, bool write) {
    if (write && !q->readers) return -EPIPE;
    unsigned avail = write ? PIPE_CAP - q->size : q->size;
    if (!avail) {
        if (write || q->writers) block(t, WAIT_PIPE, q);
        return 0;
    }
    n = MIN(n, avail);
    unsigned pos = write ? (q->head + q->size) % PIPE_CAP : q->head;
    for (unsigned i = 0; i < n; i++) {
        if (write)
            q->data[pos] = buf[i];
        else
            buf[i] = q->data[pos];
        pos = (pos + 1) % PIPE_CAP;
    }
    if (write)
        q->size += n;
    else {
        q->head = pos;
        q->size -= n;
    }
    wake(WAIT_PIPE, q);
    return n;
}
int transfer(struct task *t, struct file *f, uintptr_t addr, unsigned n, bool write) {
    if ((f->flags & 3) == (write ? O_RDONLY : O_WRONLY)) return -EBADF;
    if (!n) return 0;
    n = MIN(n, 65536u);
    if (!user_range(t->proc->mm, addr, n, !write)) return -EFAULT;
    uint8_t *buf = (void *)addr;
    switch (f->kind) {
    case LOCAL: return local_io(f->local,buf,n,write);
    case AUDIO: return write ? audio_write(t,f,buf,n) : -EBADF;
    case UART2: return uart_io(t,f,buf,n,write);
    case INET: return socket_io(t, f, buf, n, write, 0);
    case SINK:
        return write ? n : 0;
    case ZERO:
        if (!write) memset(buf, 0, n);
        return n;
    case PIPE:
        if (write && !f->pipe->readers && t->proc->linux_abi) send_signal(t, 13, t->proc->pid);
        if ((f->flags & O_NONBLOCK) && (write ? (f->pipe->readers && f->pipe->size == PIPE_CAP)
                                              : (!f->pipe->size && f->pipe->writers)))
            return -EAGAIN;
        int ret = pipe_io(t, f->pipe, buf, n, write);
        if (ret > 0) file_changed(f);
        return ret;
    case TTY: {
        if (write) {
            console_bytes((char *)buf, n);
            return n;
        }
        char ch = keyboard_buffer_pop();
        fbcon_set_cursor_visible(!ch);
        if (!ch) {
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            block(t, WAIT_INPUT, NULL);
            return 0;
        }
        *buf = ch;
        file_changed(f);
        return 1;
    }
    case REPORT:
        if (f->off >= f->node.size) return 0;
        n = MIN(n, f->node.size - f->off);
        memcpy(buf, f->report + f->off, n);
        f->off += n;
        return n;
    case DISK: {
        if (f->node.type == VFS_TYPE_DIR) return -EISDIR;
        if (write && (f->flags & O_APPEND)) {
            fill(&f->node, f->node.internal_id);
            f->off = f->node.size;
        }
        int result = write ? ext2_write_file(f->node.internal_id, f->off, n, buf)
                           : ext2_vfs_read(&f->node, f->off, n, buf);
        if (result > 0) f->off += result;
        return result;
    }
    default:
        return -EISDIR;
    }
}
static int path_call(struct task *t) {
    struct process *p = t->proc;
    char path[PATH_LEN], other[PATH_LEN];
    uintptr_t arg = t->regs.rcx;
    unsigned nr = t->regs.rax;
    if (!path_from(p, t->regs.rbx, path)) return -ENOENT;
    if (nr == SYS_OPEN) return open_file(p, path, arg, 0644);
    vfs_node_t node = {0}, dir, dir2;
    int kind = special(path);
    int err = lookup(p, path, &node);
    if (kind != DISK && kind != PROC_DIR) {
        node.mode = kind == REPORT ? 0100444 : 0020666;
        err = 0;
    }
    if (nr == SYS_ACCESS) return err ? err : permitted(p, &node, arg) ? 0 : -EACCES;
    if (nr == SYS_STAT) {
        if (err) return err;
        if (!user_range(p->mm, arg, sizeof(struct stat), true)) return -EFAULT;
        struct stat st = {.st_ino = node.internal_id,
                          .st_dev = kind + 1,
                          .st_mode = node.mode,
                          .st_uid = node.uid, .st_gid = node.gid,
                          .st_size = node.size,
                          .st_nlink = 1,
                          .st_blksize = 1024,
                          .st_blocks = (node.size + 511) / 512};
        memcpy((void *)arg, &st, sizeof(st));
        return 0;
    }
    if (nr == SYS_CHDIR) {
        if (err || node.type != VFS_TYPE_DIR) return -ENOTDIR;
        if (!permitted(p, &node, 1)) return -EACCES;
        strcpy(p->cwd, path);
        return 0;
    }
    if (kind != DISK || !strncmp(path, "/dev/", 5) || !strncmp(path, "/proc/", 6)) return -EROFS;
    const char *name = parent(p, path, &dir);
    if (!name) return err ? err : -ENOENT;
    if (nr == SYS_TOUCH && !err) {
        if (!permitted(p, &node, 2) && p->uid != node.uid) return -EACCES;
        return ext2_touch(node.internal_id) ? 0 : -EIO;
    }
    if (nr == SYS_MKDIR || nr == SYS_TOUCH) {
        if (!err) return -EEXIST;
        if (err != -ENOENT || (nr == SYS_TOUCH && !arg)) return err;
        if (!permitted(p, &dir, 3)) return -EACCES;
        unsigned mode = nr == SYS_TOUCH ? 0666 : p->linux_abi ? arg : 0777;
        unsigned ino = nr == SYS_TOUCH ? ext2_create(dir.internal_id, name) : ext2_mkdir(dir.internal_id, name);
        return ino && ext2_owner(ino, p->uid, p->gid, mode & ~p->umask) ? 0 : -ENOSPC;
    }
    if (err) return err;
    if (!removable(p, &dir, &node)) return -EACCES;
    if (nr == SYS_RENAME) {
        if (!path_from(p, arg, other)) return -ENOENT;
        if (special(other) != DISK || !strncmp(other, "/proc/", 6) || !strncmp(other, "/dev/", 5))
            return -EROFS;
        const char *dest = parent(p, other, &dir2);
        if (!dest) return -ENOENT;
        vfs_node_t target;
        int result = lookup(p, other, &target);
        if (result && result != -ENOENT) return result;
        if (!removable(p, &dir2, result ? NULL : &target)) return -EACCES;
        return ext2_rename(&dir, name, &dir2, dest);
    }
    return ext2_remove(&dir, name, nr == SYS_RMDIR);
}
static long perform(struct task *t) {
    struct process *p = t->proc;
    unsigned nr = t->regs.rax, fd = t->regs.rbx, n = t->regs.rdx;
    uintptr_t arg = t->regs.rcx;
    struct file *f = fd < MAX_FD ? p->files[fd] : NULL;
    switch (nr) {
    case SYS_OPEN:
    case SYS_TOUCH:
    case SYS_MKDIR:
    case SYS_ACCESS:
    case SYS_STAT:
    case SYS_CHDIR:
    case SYS_UNLINK:
    case SYS_RMDIR:
    case SYS_RENAME:
        return path_call(t);
    case SYS_WM_EVENT: case SYS_WM_BLIT: case SYS_WM_INFO:
        return display_call(t);
    case SYS_MEMFD_CREATE: case SYS_SEND_FD: case SYS_RECV_FD:
        return local_call(t);
    case SYS_SOCKET:
    case SYS_CONNECT:
    case SYS_BIND:
    case SYS_LISTEN:
    case SYS_ACCEPT:
    case SYS_SOCKETCALL:
        if (nr==SYS_SOCKET ? fd==1 : f && f->kind==LOCAL) return local_call(t);
        return socket_call(t);
    case SYS_SYNC:
        return buffer_sync() ? 0 : -EIO;
    case SYS_MOUSE_READ: {
        struct mouse_event ev = {0};
        if (!user_range(p->mm, t->regs.rbx, sizeof(ev), true)) return -EFAULT;
        if (mouse_event_pop(&ev)) return -EAGAIN;
        memcpy((void *)t->regs.rbx, &ev, sizeof(ev));
        return 0;
    }
    case SYS_PIPE:
        return pipe_create(p, t->regs.rbx);
    case SYS_GETCWD: {
        size_t len = strlen(p->cwd) + 1;
        if (len > arg || !user_range(p->mm, t->regs.rbx, len, true)) return -ERANGE;
        memcpy((void *)t->regs.rbx, p->cwd, len);
        return len;
    }
    case SYS_ISATTY:
        return f && f->kind == TTY;
    case SYS_CLEAR:
        fbcon_clear();
        return 0;
    case SYS_TTY_MOVE:
        return fbcon_move_cursor(fd, arg);
    case SYS_TTY_INTERRUPT:
        return keyboard_take_interrupt();
    case SYS_READ_RAW:
        return (unsigned char)keyboard_buffer_pop();
    case SYS_CLOSE:
        if (!f) return -EBADF;
        p->files[fd] = NULL;
        p->cloexec[fd] = false;
        drop(f);
        return 0;
    case SYS_DUP2: {
        unsigned dst = arg;
        if (!f || dst >= MAX_FD) return -EBADF;
        if (dst == fd) return dst;
        p->cloexec[dst] = false;
        f->refs++;
        drop(p->files[dst]);
        p->files[dst] = f;
        return dst;
    }
    case SYS_READ:
    case SYS_WRITE:
        if (!f) return -EBADF;
        return transfer(t, f, arg, n, nr == SYS_WRITE);
    case SYS_GETDENTS: {
        struct dirent de = {0};
        if (!f) return -EBADF;
        if (n < sizeof(de) || !user_range(p->mm, arg, sizeof(de), true)) return -EFAULT;
        if (f->kind == PROC_DIR) {
            if (f->off >= COUNT(reports)) return 0;
            strcpy(de.d_name, reports[f->off++]);
            de.d_type = 1;
            de.d_ino = de.d_off = f->off;
            de.d_reclen = sizeof(de);
        } else {
            if (f->kind != DISK || f->node.type != VFS_TYPE_DIR) return -ENOTDIR;
            if (!ext2_vfs_readdir(&f->node, &f->off, &de)) return 0;
        }
        memcpy((void *)arg, &de, sizeof(de));
        return sizeof(de);
    }
    case SYS_LSEEK: {
        if (!f || (f->kind != DISK && f->kind != REPORT)) return -ESPIPE;
        if (f->kind == DISK) fill(&f->node, f->node.internal_id);
        int64_t pos = (int32_t)arg + (int64_t)(n == 2 ? f->node.size : n == 1 ? f->off : 0);
        if (n > 2 || pos < 0 || pos > INT32_MAX) return -EINVAL;
        return f->off = pos;
    }
    default:
        return -ENOSYS;
    }
}

long file_call(struct task *t) {
    long result = perform(t);
    if (result >= 0 && g_root_drive != DISK_BOOT_DRIVE) {
        if (t->regs.rax == SYS_WRITE) {
            unsigned fd = t->regs.rbx;
            if (fd >= MAX_FD || !t->proc->files[fd] || t->proc->files[fd]->kind != DISK)
                return result;
        }
        switch (t->regs.rax) {
        case SYS_WRITE:
        case SYS_OPEN:
        case SYS_MKDIR:
        case SYS_UNLINK:
        case SYS_RENAME:
        case SYS_TOUCH:
        case SYS_RMDIR:
        case SYS_CLOSE:
            if (!buffer_sync()) return -EIO;
        }
    }
    return result;
}

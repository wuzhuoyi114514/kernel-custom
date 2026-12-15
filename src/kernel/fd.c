#include "fd.h"
#include "task.h"
#include "tty.h"
#include "debug.h"
#include "memory.h"
#include "pipe.h"
#include "string.h"
#include "dirent.h"
#include "vfs.h"
#include "mount.h"
#include "fs_runtime.h"
#include "shell_state.h"
#include "fb.h"
#include "fbcon.h"
#include "shell_api.h"
#include <sys/wait.h>
#include <time.h>
#include <errno.h>
#include "procfs.h"
#include "net.h"

file_t **fd_table_alloc(void) {
    file_t **t = (file_t **)kmalloc(FD_MAX * sizeof(file_t *));
    if (t) {
        for (int i = 0; i < FD_MAX; i++) t[i] = NULL;
    }
    return t;
}

void fd_table_free(file_t **table) {
    if (!table) return;
    for (int i = 0; i < FD_MAX; i++) {
        if (table[i]) fd_close(table, i);
    }
    kfree(table);
}

int fd_alloc(file_t **table, file_t *f) {
    if (!table || !f) return -1;
    for (int i = 0; i < FD_MAX; i++) {
        if (table[i] == NULL) {
            f->refcount++;
            table[i] = f;
            return i;
        }
    }
    return -1;
}

file_t *fd_get_file(file_t **table, int fd) {
    if (!table || fd < 0 || fd >= FD_MAX) return NULL;
    return table[fd];
}

int fd_close(file_t **table, int fd) {
    if (!table || fd < 0 || fd >= FD_MAX || !table[fd]) return -1;
    file_t *f = table[fd];
    table[fd] = NULL;
    bool flush = f->refcount == 1 && f->node.type == VFS_TYPE_FILE &&
                 (f->flags & (3u | O_CREAT)) && !f->shared;
    file_put(f);
    return flush && !buffer_sync() ? -EIO : 0;
}

void file_put(file_t *f) {
    if (--f->refcount == 0) {
        if (f->socket) local_socket_close(f->socket);
        if (f->inet) net_close(f->inet);
        if (f->shared) shared_file_close(f->shared);
        if (f->is_pipe && f->pipe) {
            /* Only mark the end that was actually open on this fd */
            if (f->flags == O_RDONLY) {
                f->pipe->read_closed = true;
                wake_up(&f->pipe->write_wait);
            }
            if (f->flags == O_WRONLY) {
                f->pipe->write_closed = true;
                wake_up(&f->pipe->read_wait);
            }
            pipe_unref(f->pipe);
        }
        if (f->used) {
            kfree(f->snapshot);
            kfree(f);
        }
    }
}

/* Create default fd table: fd 0/1/2 → tty */
file_t **fd_table_create_default(void) {
    file_t **t = fd_table_alloc();
    if (!t) return NULL;

    vfs_node_t tty_node;
    if (!vfs_resolve_path("/dev/tty", &tty_node)) {
        fd_table_free(t);
        return NULL;
    }

    for (int i = 0; i < 3; i++) {
        file_t *f = (file_t *)kmalloc(sizeof(file_t));
        if (!f) { fd_table_free(t); return NULL; }
        memset(f, 0, sizeof(*f));
        f->node          = tty_node;
        f->offset        = 0;
        f->flags         = O_RDWR;
        f->refcount      = 1;
        f->used          = true;
        f->is_pipe       = false;
        f->pipe          = NULL;
        f->snapshot      = NULL;
        t[i] = f;
    }
    return t;
}

/* Copy an fd table for fork: dup each entry with refcount++ */
file_t **fd_table_dup(file_t **src) {
    if (!src) return fd_table_alloc();
    file_t **t = fd_table_alloc();
    if (!t) return NULL;
    for (int i = 0; i < FD_MAX; i++) {
        if (src[i]) {
            src[i]->refcount++;
            t[i] = src[i];
        }
    }
    return t;
}

/* Split `path` into its parent directory node and final component name.
   Returns true on success (out_parent/out_name filled; out_name points into
   a caller buffer, out_parent is a valid directory node). */
static bool path_split_parent(const char *path, vfs_node_t *out_parent,
                              char *out_name, uint32_t name_cap) {
    if (!path || *path == '\0') return false;

    /* Find the last '/'. */
    const char *slash = NULL;
    for (const char *p = path; *p; p++) {
        if (*p == '/') slash = p;
    }

    const char *name = (slash) ? slash + 1 : path;
    uint32_t nlen = 0;
    for (const char *p = name; *p; p++) {
        if (++nlen >= name_cap) return false;
    }
    if (nlen == 0 || !strcmp(name, ".") || !strcmp(name, "..")) return false;
    char canonical[SHELL_CWD_PATH_MAX];
    strcpy(canonical, current_task->cwd_path);
    if (!vfs_update_cwd_path(canonical, path)) return false;
    mount_entry_t *mount = vfs_mount_lookup(canonical);
    if (mount && !strcmp(mount->mountpoint, canonical)) return false;
    memcpy(out_name, name, nlen + 1);

    if (slash == path) {
        *out_parent = g_root_node;
        return true;
    }
    if (slash) {
        /* Parent is the path up to the last slash. */
        char parent_path[128];
        uint32_t plen = (uint32_t)(slash - path);
        if (plen >= sizeof(parent_path)) return false;
        memcpy(parent_path, path, plen);
        parent_path[plen] = '\0';
        return vfs_resolve_path(parent_path, out_parent);
    }

    /* No slash: parent is the current working directory. */
    *out_parent = current_task->cwd_node;
    return (out_parent->type == VFS_TYPE_DIR);
}

int do_open(const char *path, uint32_t flags) {
    if (!current_task || !path) return -1;

    vfs_node_t node;
    if (!vfs_resolve_path(path, &node)) {
        if (!(flags & O_CREAT)) return -1;

        vfs_node_t parent;
        char name[VFS_NAME_MAX + 1];
        if (!path_split_parent(path, &parent, name, sizeof(name))) return -1;
        if (!vfs_create(&parent, name, &node)) return -1;
    } else if ((flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL)) return -EEXIST;

    /* Allow opening regular files, directories and character devices */
    if (node.type != VFS_TYPE_FILE && node.type != VFS_TYPE_DIR &&
        node.type != VFS_TYPE_CHAR) return -1;
    uint32_t access_mode = flags & 3u;
    if (access_mode == 3u) return -1;
    if (access_mode != O_RDONLY &&
        (node.type == VFS_TYPE_DIR || !node.fs->ops->write)) return -1;
    if ((flags & O_TRUNC) && access_mode == O_RDONLY) return -1;

    if ((flags & O_TRUNC) && node.type == VFS_TYPE_FILE) {
        if (!vfs_truncate(&node)) return -1;
    }

    file_t *f = (file_t *)kmalloc(sizeof(file_t));
    if (!f) return -1;
    memset(f, 0, sizeof(file_t));
    f->node          = node;
    f->offset        = 0;
    f->flags         = flags;
    /* refcount starts at 0; fd_alloc() bumps it for the new table entry. */
    f->used          = true;
    f->is_pipe       = false;
    f->pipe          = NULL;

    if (node.type == VFS_TYPE_FILE && node.fs->ops->snapshot) {
        uint32_t snapshot_size = 0;
        if (node.fs->ops->snapshot(&f->node, &f->snapshot, &snapshot_size) < 0) {
            kfree(f);
            return -1;
        }
        f->node.size = snapshot_size;
    }

    if (flags & O_APPEND) f->offset = f->node.size;

    file_t **table = current_task->fd_table;
    if (!table) { kfree(f->snapshot); kfree(f); return -1; }
    int fd = fd_alloc(table, f);
    if (fd < 0) { kfree(f->snapshot); kfree(f); }
    return fd;
}

/* The caller handles descriptor access checks and blocking pipes. */
int fd_write_data(file_t *file, const void *data, uint32_t size) {
    if (file->node.type == VFS_TYPE_CHAR)
        return vfs_write(&file->node, 0, size, data);
    if (file->node.type != VFS_TYPE_FILE) return -1;
    uint32_t offset = file->flags & O_APPEND ? file->node.size : file->offset;
    if (size > UINT32_MAX - offset) return -1;
    int n = vfs_write(&file->node, offset, size, data);
    if (n < 0) return -1;
    file->offset = offset + n;
    return n;
}

int do_dup2(int oldfd, int newfd) {
    file_t **table = current_task ? current_task->fd_table : NULL;
    if (!table) return -1;
    file_t *old = fd_get_file(table, oldfd);
    if (!old) return -1;

    /* If newfd is valid and open, close it first */
    if (newfd < 0 || newfd >= FD_MAX) return -1;

    /* POSIX: if oldfd == newfd, just return newfd */
    if (oldfd == newfd) return newfd;

    if (table[newfd]) fd_close(table, newfd);

    old->refcount++;
    table[newfd] = old;
    current_task->close_on_exec[newfd] = false;
    return newfd;
}

int do_pipe(int pipefd[2]) {
    if (!current_task || !pipefd) return -1;
    pipe_t *p = pipe_alloc();
    if (!p) return -1;

    /* Create read-end file descriptor */
    file_t *rf = (file_t *)kmalloc(sizeof(file_t));
    if (!rf) { pipe_unref(p); return -1; }
    memset(rf, 0, sizeof(file_t));
    rf->flags    = O_RDONLY;
    /* refcount starts at 0; fd_alloc() bumps it for the table entry. */
    rf->used     = true;
    rf->is_pipe  = true;
    rf->pipe     = p;
    int rfd = fd_alloc(current_task->fd_table, rf);
    if (rfd < 0) { kfree(rf); pipe_unref(p); return -1; }

    /* Create write-end file descriptor */
    file_t *wf = (file_t *)kmalloc(sizeof(file_t));
    if (!wf) { do_close(rfd); return -1; }
    memset(wf, 0, sizeof(file_t));
    wf->flags    = O_WRONLY;
    wf->used     = true;
    wf->is_pipe  = true;
    wf->pipe     = p;
    pipe_ref(p);
    int wfd = fd_alloc(current_task->fd_table, wf);
    if (wfd < 0) { kfree(wf); pipe_unref(p); do_close(rfd); return -1; }

    pipefd[0] = rfd;
    pipefd[1] = wfd;
    return 0;
}

int do_close(int fd) {
    if (!current_task) return -1;
    int result = fd_close(current_task->fd_table, fd);
    if (result == -1) return -1;
    current_task->close_on_exec[fd] = false;
    return result;
}

int do_stat(const char *path, struct stat *statbuf) {
    if (!current_task || !path || !statbuf) return -1;
    vfs_node_t node;
    if (!vfs_resolve_path(path, &node)) return -1;

    memset(statbuf, 0, sizeof(*statbuf));
    statbuf->st_dev = 0;
    for (uint32_t i = 0; i < vfs_mount_count(); i++) {
        const mount_entry_t *m = vfs_mount_get(i);
        if (m && m->fs == node.fs) { statbuf->st_dev = i + 1; break; }
    }
    statbuf->st_ino = node.internal_id;
    statbuf->st_mode = node.mode;
    statbuf->st_nlink = 1;
    statbuf->st_uid = node.uid;
    statbuf->st_gid = node.gid;
    statbuf->st_rdev = 0;
    statbuf->st_size = node.size;
    statbuf->st_blksize = 1024;
    statbuf->st_blocks = (node.size + 511) / 512;
    return 0;
}

int do_lseek(int fd, uint32_t offset, int whence) {
    if (!current_task) return -1;
    file_t *f = fd_get_file(current_task->fd_table, fd);
    if (!f || f->socket || f->inet || f->shared) return -1;

    switch (whence) {
        case 0: f->offset = offset; break;
        case 1: f->offset += offset; break;
        case 2: f->offset = f->node.size + offset; break;
        default: return -1;
    }
    return (int)f->offset;
}

int do_getdents(int fd, struct dirent *dirp, uint32_t count) {
    if (!current_task || !dirp || count < sizeof(struct dirent)) return -1;
    file_t *f = fd_get_file(current_task->fd_table, fd);
    if (!f || f->is_pipe || f->node.type != VFS_TYPE_DIR) return -1;

    uint32_t cookie = f->offset;
    if (!vfs_readdir(&f->node, &cookie, dirp)) return 0;
    f->offset = cookie;
    return (int)dirp->d_reclen;
}

int do_getcwd(char *buf, uint32_t size) {
    if (!current_task || !buf || size == 0) return -1;
    uint32_t len = (uint32_t)strlen(current_task->cwd_path);
    if (len >= size) return -1;
    memcpy(buf, current_task->cwd_path, len + 1);
    return (int)len;
}

int do_chdir(const char *path) {
    if (!current_task || !path) return -1;
    vfs_node_t target;
    if (!vfs_resolve_path(path, &target) || target.type != VFS_TYPE_DIR ||
        !vfs_update_cwd_path(current_task->cwd_path, path)) return -1;
    current_task->cwd_node = target;
    return 0;
}

int do_access(const char *pathname, int mode) {
    (void)mode;
    if (!current_task || !pathname) return -1;
    vfs_node_t node;
    if (!vfs_resolve_path(pathname, &node)) return -1;
    return 0;
}

int do_mkdir(const char *path) {
    if (!current_task || !path) return -1;

    /* Refuse if something already exists at `path`. */
    vfs_node_t existing;
    if (vfs_resolve_path(path, &existing)) return -1;

    vfs_node_t parent;
    char name[VFS_NAME_MAX + 1];
    if (!path_split_parent(path, &parent, name, sizeof(name))) return -1;

    vfs_node_t out;
    if (!vfs_mkdir(&parent, name, &out)) return -1;
    return buffer_sync() ? 0 : -EIO;
}

/* File descriptions cache inode numbers, and tasks cache absolute directory
 * names. Don't recycle a referenced inode or invalidate a working directory. */
static bool busy(const vfs_node_t *node, const char *path, bool destroying) {
    char absolute[SHELL_CWD_PATH_MAX];
    strcpy(absolute, current_task->cwd_path);
    if (!vfs_update_cwd_path(absolute, path)) return true;
    int length = strlen(absolute);
    for (unsigned i = 0; i < MAX_TASKS; i++) {
        task_t *task = &tasks[i];
        if (task->state == TASK_UNUSED || task->state == TASK_ZOMBIE) continue;
        if (node->type == VFS_TYPE_DIR && !strncmp(task->cwd_path, absolute, length) &&
            (!task->cwd_path[length] || task->cwd_path[length] == '/')) return true;
        if (!destroying || !task->fd_table) continue;
        for (unsigned j = 0; j < FD_MAX; j++) {
            file_t *f = task->fd_table[j];
            if (f && f->node.fs == node->fs && f->node.internal_id == node->internal_id) return true;
        }
    }
    return false;
}

static int sync_change(int result) {
    if (result) return result;
    return buffer_sync() ? 0 : -EIO;
}

int do_remove(const char *path, bool directory) {
    vfs_node_t parent, node;
    char name[VFS_NAME_MAX + 1];
    if (!vfs_resolve_path(path, &node)) return -ENOENT;
    if (!path_split_parent(path, &parent, name, sizeof(name)) || parent.fs != node.fs) return -EBUSY;
    if (!parent.fs->ops->remove) return -EROFS;
    if (busy(&node, path, true)) return -EBUSY;
    return sync_change(parent.fs->ops->remove(&parent, name, directory));
}

int do_rename(const char *old, const char *path) {
    vfs_node_t from, to, node, target;
    char source[VFS_NAME_MAX + 1], dest[VFS_NAME_MAX + 1];
    if (!vfs_resolve_path(old, &node)) return -ENOENT;
    if (!path_split_parent(old, &from, source, sizeof(source)) ||
        !path_split_parent(path, &to, dest, sizeof(dest))) return -EINVAL;
    if (from.fs != node.fs || to.fs != from.fs) return -EXDEV;
    if (!from.fs->ops->rename) return -EROFS;
    if (vfs_resolve_path(path, &target)) {
        if (target.fs != to.fs) return -EBUSY;
        if (target.internal_id == node.internal_id) return 0;
        if (busy(&target, path, true)) return -EBUSY;
    }
    if (busy(&node, old, false)) return -EBUSY;
    return sync_change(from.fs->ops->rename(&from, source, &to, dest));
}

int do_touch(const char *path, bool create) {
    vfs_node_t node;
    if (!vfs_resolve_path(path, &node)) {
        if (!create) return -ENOENT;
        int fd = do_open(path, O_WRONLY | O_CREAT | O_EXCL);
        return fd < 0 ? -EACCES : do_close(fd);
    }
    if (!node.fs->ops->touch) return -EROFS;
    return sync_change(node.fs->ops->touch(node.internal_id) ? 0 : -EIO);
}

static void *heap_brk = NULL;

int do_brk(void *brk) {
    if (brk == NULL) {
        return (int)(uint32_t)heap_brk;
    }
    if (heap_brk == NULL) {
        heap_brk = brk;
        return (int)(uint32_t)brk;
    }
    heap_brk = brk;
    return (int)(uint32_t)brk;
}

int do_getpid(void) {
    return (current_task) ? (int)current_task->pid : -1;
}

int do_getppid(void) {
    return (current_task) ? (int)current_task->parent_pid : -1;
}

int do_fb_get(uint32_t *fb_addr, uint32_t *fb_w, uint32_t *fb_h) {
    if (!fb_is_ready()) return -1;
    fbcon_invalidate();
    if (fb_addr) *fb_addr = (uint32_t)fb_get_base();
    if (fb_w) *fb_w = fb_get_width();
    if (fb_h) *fb_h = fb_get_height();
    return 0;
}

int do_kill(int pid, int sig) {
    if (!current_task || pid < 1 || sig < 0 || sig >= 32) return -1;

    task_t *t = NULL;
    for (int i = 0; i < MAX_TASKS; i++) {
        if (tasks[i].state != TASK_UNUSED && tasks[i].pid == (uint32_t)pid) {
            t = &tasks[i];
            break;
        }
    }
    if (!t) return -1;

    if (pid == 1 && sig) return -EACCES;
    if (sig == 0) return 0; /* existence check */

    uint32_t handler = t->signal_handlers[sig];
    if (handler == SIG_IGN) return 0;

    if (handler != SIG_DFL) {
        t->signal_pending |= (1u << sig);
        return 0;
    }

    switch (sig) {
        case 2:  /* SIGINT  */
        case 3:  /* SIGQUIT */
        case 9:  /* SIGKILL */
        case 15: /* SIGTERM */
            t->exit_signal = sig;
            task_terminate((uint32_t)pid, 128u + (uint32_t)sig);
            return 0;
        default:
            return 0; /* other signals are ignored by default */
    }
}

void *do_signal(int signum, void *handler) {
    if (!current_task || signum < 1 || signum >= 32) return (void *)-1;
    if (signum == 9) return (void *)-1; /* SIGKILL cannot be caught */
    uint32_t old = current_task->signal_handlers[signum];
    current_task->signal_handlers[signum] = (uint32_t)(uintptr_t)handler;
    return (void *)(uintptr_t)old;
}

static task_t *find_child(int pid) {
    if (!current_task) return NULL;
    task_t *running = NULL;
    for (int i = 0; i < MAX_TASKS; i++) {
        task_t *c = &tasks[i];
        if (c->state == TASK_UNUSED || c->collected) continue;
        if (c->parent_pid != current_task->pid) continue;
        if (pid > 0 && c->pid != (uint32_t)pid) continue;
        if (c->state == TASK_ZOMBIE) return c;
        running = c;
    }
    return running;
}

int do_waitpid(int pid, int *status, int options, struct syscall_regs *regs) {
    if (!current_task || !regs || (options & ~WNOHANG)) return -1;

    task_t *child = find_child(pid);
    if (!child) {
        return current_task->linux32.active ? -ECHILD : -1;
    }

    if (child->state == TASK_ZOMBIE) {
        if (status) *status = task_wait_status(current_task, child);
        int cpid = (int)child->pid;
        task_reap(child);
        return cpid;
    }
    if (options & WNOHANG) return 0;

    /* Child still running: block until it exits. */
    current_task->state = TASK_WAITING;
    current_task->waiting_is_waitpid = true;
    current_task->waiting_for_pid = (pid > 0) ? (uint32_t)pid : 0;
    current_task->kernel_esp = (uint32_t)regs;

    uint32_t new_esp = do_schedule();
    if (new_esp) return (int)new_esp;

    /* No runnable task (should not happen); give up blocking. */
    current_task->state = TASK_READY;
    current_task->waiting_is_waitpid = false;
    current_task->waiting_for_pid = 0;
    return -1;
}

/* ---- execve ---- */

int do_execve(const char *path, char *const argv[], char *const envp[], struct syscall_regs *regs) {
    if (!current_task || !regs) return -1;
    int err = paging_user_strlen(current_task->page_directory, path, 4096);
    if (err < 0) return err;

    vfs_node_t node;
    if (!vfs_resolve_path(path, &node)) return -ENOENT;
    if (node.type != VFS_TYPE_FILE) return -EACCES;

    uint32_t *new_pd = paging_create_user_directory();
    if (!new_pd) return -ENOMEM;

    struct elf_image image;
    uint32_t new_esp;
    err = -ENOEXEC;
    if (load_elf_program_from_vfs(&node, new_pd, &image))
        err = elf_build_stack(new_pd, &image, path, argv, envp, true, &new_esp);
    if (err < 0) {
        paging_destroy_user_directory(new_pd);
        return err;
    }

    /* Switch to the new address space and release the old one. */
    paging_switch_directory(new_pd);
    paging_destroy_user_directory(current_task->page_directory);

    current_task->page_directory = new_pd;
    current_task->user_stack_top = new_esp;
    current_task->entry_point = image.entry;
    task_set_image(current_task, &image);
    task_set_name(current_task->pid, node.name);
    for (int fd = 0; fd < FD_MAX; fd++)
        if (current_task->close_on_exec[fd]) do_close(fd);

    /* exec resets signal handlers (except those set to SIG_IGN). */
    for (int sig = 1; sig < 32; sig++) {
        if (current_task->signal_handlers[sig] != SIG_IGN) {
            current_task->signal_handlers[sig] = SIG_DFL;
        }
    }
    current_task->signal_pending = 0;
    current_task->signal_delivering = false;

    /* Rewrite the live syscall frame to start the new image. */
    memset(regs, 0, sizeof(struct syscall_regs));
    regs->eip = image.entry;
    regs->cs = 0x1B;
    regs->eflags = 0x202;
    regs->user_esp = new_esp;
    regs->user_ss = 0x23;
    regs->gs = regs->fs = regs->es = regs->ds = 0x23;

    dbg_kv("execve", "entry", image.entry);
    dbg_kv("execve", "esp", new_esp);
    return 0;
}

int do_clock_gettime(int clk_id, void *tp) {
    if (clk_id != CLOCK_MONOTONIC || !current_task) return -EINVAL;
    struct timespec *ts = tp;
    if (!paging_user_buffer(current_task->page_directory, (uint32_t)tp, sizeof(*ts), true))
        return -EFAULT;
    procfs_uptime(&ts->tv_sec, &ts->tv_nsec);
    return 0;
}

int do_nanosleep(const void *req, void *rem) {
    (void)req; (void)rem;
    return -1;
}

/* ---------------------------------------------------------------
 * Blocking pipe continuations.
 *
 * When a read()/write() on a pipe would block, the syscall handler arms a
 * kernel continuation via sleep_on(). After the task is woken, boot.s
 * iret's into kernel_block_trampoline which jumps to the continuation on
 * a fresh kernel stack (cont_esp). All state is re-derived from the
 * untouched user syscall frame, so the continuation is idempotent. It
 * returns either another task's kernel_esp (if it had to re-block) or the
 * user syscall frame pointer (when the operation finally completes), which
 * boot.s pops to iret back to user mode.
 * --------------------------------------------------------------- */

uint32_t pipe_read_cont(void) {
    current_task->blocked = false;
    struct syscall_regs *r = (struct syscall_regs *)(current_task->kernel_stack_top -
                                                     sizeof(struct syscall_regs));
    int fd = (int)r->ebx;
    char *buf = (char *)r->ecx;
    uint32_t max_len = r->edx;
    file_t *f = fd_get_file(current_task->fd_table, fd);
    int n;

    if (!f || !f->is_pipe || !f->pipe) {
        n = -1;
    } else {
        while ((n = pipe_read(f->pipe, (uint8_t *)buf, max_len)) == -1) {
            uint32_t sched = sleep_on(&f->pipe->read_wait, (uint32_t)pipe_read_cont);
            if (sched) return sched;  /* re-blocked: switch away */
            n = -1;                   /* block aborted (no runnable task) */
            break;
        }
    }
    r->eax = (uint32_t)n;
    return (uint32_t)r;
}

uint32_t pipe_write_cont(void) {
    current_task->blocked = false;
    struct syscall_regs *r = (struct syscall_regs *)(current_task->kernel_stack_top -
                                                     sizeof(struct syscall_regs));
    int fd = (int)r->ebx;
    const char *buf = (const char *)r->ecx;
    uint32_t len = r->edx;
    file_t *f = fd_get_file(current_task->fd_table, fd);
    int n;

    if (!f || !f->is_pipe || !f->pipe) {
        n = -1;
    } else {
        while ((n = pipe_write(f->pipe, (const uint8_t *)buf, len)) == -1) {
            if (f->pipe->read_closed) break;  /* EPIPE: reader gone */
            uint32_t sched = sleep_on(&f->pipe->write_wait, (uint32_t)pipe_write_cont);
            if (sched) return sched;
            break;
        }
    }
    r->eax = (uint32_t)n;
    return (uint32_t)r;
}

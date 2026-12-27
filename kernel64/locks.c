/* Linux POSIX record locks belong to a process, not an open description.
 * The kernel lock serializes both conflict checks and updates. */
#include "files.h"

enum { READ_LOCK, WRITE_LOCK, UNLOCK };
enum { GETLK = 5, SETLK, SETLKW };
struct linux_flock {
    int16_t type, whence;
    int64_t start, length;
    int32_t pid;
};
struct range {
    int64_t first, last; /* inclusive, INT64_MAX for a lock through EOF */
    unsigned ino;
    int pid, type;
};
static struct range locks[256], next[256];
static unsigned count;

/* BSD flock locks follow the open file description across dup, fork and
 * SCM_RIGHTS. They are independent of the process's POSIX record locks. */
static struct file *flocks;
void flock_release(struct file *f) {
    if (!f->flock_mode) return;
    struct file **link = &flocks;
    while (*link && *link != f) link = &(*link)->flock_next;
    if (*link) *link = f->flock_next;
    f->flock_next = NULL;
    f->flock_mode = 0;
    wake(WAIT_EVENT, NULL);
}

long flock_op(struct task *t, struct file *f, unsigned op) {
    enum { SH = 1, EX = 2, NB = 4, UN = 8 };
    unsigned mode = op & ~NB;
    if (f->kind != DISK || (mode != SH && mode != EX && mode != UN)) return -EINVAL;
    if (f->flock_mode == mode) return 0;
    flock_release(f);
    if (mode == UN) return 0;
    for (struct file *other = flocks; other; other = other->flock_next) {
        if (other->node.internal_id != f->node.internal_id ||
            (mode == SH && other->flock_mode == SH)) continue;
        if (op & NB) return -EAGAIN;
        if (t->pending & ~t->blocked) return -EINTR;
        block(t, WAIT_EVENT, NULL);
        return 0;
    }
    f->flock_mode = mode;
    f->flock_next = flocks;
    flocks = f;
    return 0;
}

void unlock_file(struct process *p, struct file *f) {
    if (!f || f->kind != DISK) return;
    unsigned kept = 0;
    for (unsigned i = 0; i < count; i++)
        if (locks[i].pid != p->pid || locks[i].ino != f->node.internal_id)
            locks[kept++] = locks[i];
    if (count != kept) wake(WAIT_EVENT, NULL);
    count = kept;
}

long record_lock(struct task *t, struct file *f, unsigned op, uintptr_t ptr) {
    struct process *p = t->proc;
    struct linux_flock fl;
    if (f->kind != DISK || f->node.type != VFS_TYPE_FILE) return -EINVAL;
    if (!user_range(p->mm, ptr, sizeof fl, op == GETLK)) return -EFAULT;
    memcpy(&fl, (void *)ptr, sizeof fl);
    if (fl.type < READ_LOCK || fl.type > UNLOCK || (op == GETLK && fl.type == UNLOCK))
        return -EINVAL;
    if (op != GETLK && ((fl.type == READ_LOCK && (f->flags & 3) == O_WRONLY) ||
                       (fl.type == WRITE_LOCK && (f->flags & 3) == O_RDONLY))) return -EBADF;
    if (fl.whence < 0 || fl.whence > 2) return -EINVAL;
    if (fl.whence == 2) fill(&f->node, f->node.internal_id);
    int64_t base = fl.whence == 2 ? f->node.size : fl.whence ? f->off : 0;
    struct range r = {.ino = f->node.internal_id, .pid = p->pid, .type = fl.type,
                      .last = INT64_MAX};
    if (__builtin_add_overflow(base, fl.start, &r.first) || r.first < 0) return -EINVAL;
    if (fl.length < 0) {
        r.last = r.first - 1;
        r.first += fl.length;
        if (r.first < 0) return -EINVAL;
    } else if (fl.length && __builtin_add_overflow(r.first, fl.length - 1, &r.last))
        return -EINVAL;

    if (r.type != UNLOCK) {
        for (unsigned i = 0; i < count; i++) {
            struct range l = locks[i];
            if (r.ino != l.ino || r.pid == l.pid || l.last < r.first || l.first > r.last ||
                (l.type == READ_LOCK && r.type == READ_LOCK)) continue;
            if (op == SETLK) return -EAGAIN;
            if (op == SETLKW) {
                if (t->pending & ~t->blocked) return -EINTR;
                block(t, WAIT_EVENT, NULL);
                return 0;
            }
            fl.type = l.type;
            fl.whence = 0;
            fl.start = l.first;
            fl.length = l.last == INT64_MAX ? 0 : l.last - l.first + 1;
            fl.pid = l.pid;
            memcpy((void *)ptr, &fl, sizeof fl);
            return 0;
        }
    }
    if (op == GETLK) {
        fl.type = UNLOCK;
        memcpy((void *)ptr, &fl, sizeof fl);
        return 0;
    }
    /* Replace the owner's overlapping intervals atomically. A conversion
     * can leave both a left and a right fragment of the original lock. */
    unsigned n = 0;
    for (unsigned i = 0; i < count; i++) {
        struct range l = locks[i];
        if (l.ino != r.ino || l.pid != r.pid || l.last < r.first || l.first > r.last) {
            if (n == COUNT(next)) return -ENOLCK;
            next[n++] = l;
            continue;
        }
        if (l.first < r.first) {
            if (n == COUNT(next)) return -ENOLCK;
            next[n] = l;
            next[n++].last = r.first - 1;
        }
        if (l.last > r.last) {
            if (n == COUNT(next)) return -ENOLCK;
            next[n] = l;
            next[n++].first = r.last + 1;
        }
    }
    if (r.type != UNLOCK) {
        for (unsigned i = 0; i < n;) {
            struct range l = next[i];
            if (l.ino == r.ino && l.pid == r.pid && l.type == r.type &&
                (l.last == r.first - 1 || r.last == l.first - 1)) {
                if (l.first < r.first) r.first = l.first;
                if (l.last > r.last) r.last = l.last;
                next[i] = next[--n];
            } else i++;
        }
        if (n == COUNT(next)) return -ENOLCK;
        next[n++] = r;
    }
    memcpy(locks, next, n * sizeof(*next));
    count = n;
    wake(WAIT_EVENT, NULL);
    return 0;
}

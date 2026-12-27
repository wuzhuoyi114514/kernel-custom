#include "files.h"

#define PTY_COUNT 16
#define PTY_CAP 4096

struct byte_ring {
    unsigned head, count;
    uint8_t data[PTY_CAP];
};
struct pty_termios {
    unsigned in, out, control, local;
    uint8_t line, cc[19];
    unsigned ispeed, ospeed;
};
struct pty_pair {
    unsigned number, slave_files;
    int foreground, session;
    unsigned uid;
    bool allocated, master_open, locked;
    uint16_t rows, cols, xpixels, ypixels;
    struct byte_ring input, output;
    struct pty_termios termios;
};
static struct pty_pair pairs[PTY_COUNT];

static struct pty_termios default_termios(void) {
    return (struct pty_termios){0x500, 5, 0xbf, 0x8a3b, 0,
        {3, 28, 127, 21, 4, 0, 1, 0, 17, 19, 26}, 38400, 38400};
}

static int pty_number(const char *path) {
    static const char prefix[] = "/dev/pts/";
    if (strncmp(path, prefix, sizeof(prefix) - 1)) return -1;
    const char *p = path + sizeof(prefix) - 1;
    if (!*p) return -1;
    unsigned n = 0;
    for (; *p; ++p) {
        if (*p < '0' || *p > '9') return -1;
        n = n * 10 + (unsigned)(*p - '0');
        if (n >= PTY_COUNT) return -1;
    }
    return (int)n;
}

static struct pty_pair *controlling(int sid) {
    for (unsigned i = 0; i < PTY_COUNT; ++i)
        if (pairs[i].master_open && pairs[i].session == sid) return &pairs[i];
    return NULL;
}

static void foreground_signal(struct pty_pair *p, int sig) {
    if (!p->session || !p->foreground) return;
    for (unsigned i = 0; i < MAX_TASKS; ++i) {
        struct task *t = tasks[i];
        if (t && t->tid == t->proc->pid && t->proc->sid == p->session &&
            t->proc->pgid == p->foreground)
            notify_process(t->tid, sig, 0);
    }
}

int pty_open(struct process *proc, struct file *f, const char *path) {
    if (!strcmp(path, "/dev/ptmx")) {
        for (unsigned i = 0; i < PTY_COUNT; ++i) {
            struct pty_pair *p = &pairs[i];
            if (p->allocated) continue;
            memset(p, 0, sizeof(*p));
            p->number = i;
            p->uid = proc->uid;
            p->allocated = p->master_open = p->locked = true;
            p->rows = 25; p->cols = 80;
            p->termios = default_termios();
            f->kind = PTY_MASTER;
            f->pty = p;
            return 0;
        }
        return -EAGAIN;
    }
    if (!strcmp(path, "/dev/tty")) {
        struct pty_pair *p = controlling(proc->sid);
        if (!p) return 0; /* Keep the native console for non-PTY sessions. */
        p->slave_files++;
        f->kind = PTY_SLAVE;
        f->pty = p;
        return 0;
    }
    int number = pty_number(path);
    if (number < 0) return -ENOENT;
    struct pty_pair *p = &pairs[number];
    if (!p->allocated || !p->master_open) return -EIO;
    if (p->locked) return -EIO;
    if (proc->uid && proc->uid != p->uid) return -EACCES;
    if (!(f->flags & 0400) && proc->sid == proc->pid && !p->session && !controlling(proc->sid)) {
        p->session = proc->sid;
        p->foreground = proc->pgid;
    }
    p->slave_files++;
    f->kind = PTY_SLAVE;
    f->pty = p;
    return 0;
}

static void maybe_free(struct pty_pair *p) {
    if (!p->master_open && !p->slave_files) memset(p, 0, sizeof(*p));
}

void pty_close(struct file *f) {
    struct pty_pair *p = f->pty;
    if (!p) return;
    if (f->kind == PTY_MASTER) {
        p->master_open = false;
        foreground_signal(p, 1); /* SIGHUP */
    }
    else if (p->slave_files) p->slave_files--;
    wake(WAIT_EVENT, NULL);
    maybe_free(p);
}

static unsigned ring_read(struct byte_ring *r, uint8_t *data, unsigned n) {
    n = MIN(n, r->count);
    for (unsigned i = 0; i < n; ++i) data[i] = r->data[(r->head + i) % PTY_CAP];
    r->head = (r->head + n) % PTY_CAP;
    r->count -= n;
    return n;
}

/* Linux x86-64 termios flags. Store input as bytes, and expose complete
 * lines to canonical readers. Readline changes the slave to noncanonical. */
enum { IGNCR = 128, ICRNL = 256, INLCR = 64, OPOST = 1, ONLCR = 4,
       ISIG = 1, ICANON = 2, ECHO = 8, ECHOE = 16 };
static void append_byte(struct byte_ring *r, uint8_t c) {
    r->data[(r->head + r->count++) % PTY_CAP] = c;
}

static bool output_byte(struct pty_pair *p, uint8_t c) {
    bool cr = c == '\n' && (p->termios.out & (OPOST | ONLCR)) == (OPOST | ONLCR);
    if (PTY_CAP - p->output.count < 1u + cr) return false;
    if (cr) append_byte(&p->output, '\r');
    append_byte(&p->output, c);
    return true;
}

static bool input_byte(struct pty_pair *p, uint8_t c) {
    struct pty_termios *attr = &p->termios;
    struct byte_ring *r = &p->input;
    if (c == '\r') {
        if (attr->in & IGNCR) return true;
        if (attr->in & ICRNL) c = '\n';
    } else if (c == '\n' && (attr->in & INLCR)) c = '\r';
    if (c && (attr->local & ISIG) && (c == attr->cc[0] || c == attr->cc[1] || c == attr->cc[10])) {
        r->count = 0;
        foreground_signal(p, c == attr->cc[0] ? 2 : c == attr->cc[1] ? 3 : 20);
        return true;
    }
    if (attr->local & ICANON) {
        if (c && (c == attr->cc[2] || c == attr->cc[3])) {
            while (r->count) {
                uint8_t prev = r->data[(r->head + r->count - 1) % PTY_CAP];
                if (prev == '\n' || prev == attr->cc[4]) break;
                r->count--;
                if ((attr->local & (ECHO | ECHOE)) == (ECHO | ECHOE)) {
                    output_byte(p, '\b');
                    output_byte(p, ' ');
                    output_byte(p, '\b');
                }
                if (c == attr->cc[2]) break;
            }
            return true;
        }
        if (r->count == PTY_CAP - 1 && c != '\n' && c != attr->cc[4]) return true;
    }
    if (r->count == PTY_CAP) return false;
    append_byte(r, c);
    if ((attr->local & ECHO) && (!(attr->local & ICANON) || c != attr->cc[4]))
        output_byte(p, c);
    return true;
}

static unsigned readable(struct file *f) {
    struct pty_pair *p = f->pty;
    if (f->kind == PTY_MASTER) return p->output.count;
    struct byte_ring *r = &p->input;
    if (!(p->termios.local & ICANON) || !p->master_open) return r->count;
    for (unsigned i = 0; i < r->count; i++) {
        uint8_t c = r->data[(r->head + i) % PTY_CAP];
        if (c == '\n' || (c && c == p->termios.cc[4])) return i + 1;
    }
    return 0;
}

int pty_io(struct task *t, struct file *f, void *data, unsigned n, bool write) {
    struct pty_pair *p = f->pty;
    bool master = f->kind == PTY_MASTER;
    bool peer = master ? p->slave_files != 0 : p->master_open;
    uint8_t *bytes = data;
    if (write) {
        if (!peer) return -EIO;
        unsigned done = 0;
        while (done < n && (master ? input_byte(p, bytes[done]) : output_byte(p, bytes[done])))
            done++;
        if (done) {
            file_changed(f);
            return done;
        }
    } else {
        unsigned available = readable(f);
        if (available) {
            unsigned done = ring_read(master ? &p->output : &p->input, bytes, MIN(n, available));
            if (!master && (p->termios.local & ICANON) && bytes[done - 1] &&
                bytes[done - 1] == p->termios.cc[4]) done--;
            file_changed(f);
            return done;
        }
        if (!peer) return master ? -EIO : 0;
        if (!master && !(p->termios.local & ICANON) && !p->termios.cc[6] && !p->termios.cc[5]) return 0;
    }
    if (f->flags & O_NONBLOCK) return -EAGAIN;
    if (t->pending & ~t->blocked) return -EINTR;
    block(t, WAIT_EVENT, NULL);
    return 0;
}

int pty_ready(struct file *f) {
    struct pty_pair *p = f->pty;
    bool master = f->kind == PTY_MASTER;
    bool peer = master ? p->slave_files != 0 : p->master_open;
    return (readable(f) ? 1 : 0) | (peer && (master ? p->input.count : p->output.count) < PTY_CAP ? 4 : 0) |
           (!peer ? 16 : 0);
}

long pty_ioctl(struct task *t, struct file *f, unsigned cmd, uintptr_t arg) {
    struct pty_pair *p = f->pty;
    if (!p || !p->allocated) return -EIO;
    struct mm *m = t->proc->mm;
    if (cmd == 0x541b) { /* FIONREAD */
        if (!user_range(m, arg, 4, true)) return -EFAULT;
        *(unsigned *)arg = readable(f);
        return 0;
    }
    if (cmd == 0x80045430 && f->kind == PTY_MASTER) { /* TIOCGPTN */
        if (!user_range(m, arg, sizeof(unsigned), true)) return -EFAULT;
        *(unsigned *)arg = p->number;
        return 0;
    }
    if (cmd == 0x40045431 && f->kind == PTY_MASTER) { /* TIOCSPTLCK */
        if (!user_range(m, arg, sizeof(int), false)) return -EFAULT;
        p->locked = *(int *)arg != 0;
        return 0;
    }
    if (cmd == 0x80045439 && f->kind == PTY_MASTER) { /* TIOCGPTLCK */
        if (!user_range(m, arg, sizeof(int), true)) return -EFAULT;
        *(int *)arg = p->locked;
        return 0;
    }
    if (cmd == 0x540e) { /* TIOCSCTTY */
        if (f->kind != PTY_SLAVE) return -ENOTTY;
        struct process *proc = t->proc;
        if (p->session == proc->sid) return 0;
        if (p->session || proc->sid != proc->pid || controlling(proc->sid)) return -EPERM;
        p->session = proc->sid;
        p->foreground = proc->pgid;
        return 0;
    }
    if (cmd == 0x540f || cmd == 0x5410) { /* TIOCGPGRP / TIOCSPGRP */
        if (!user_range(m, arg, sizeof(int), cmd == 0x540f)) return -EFAULT;
        if (cmd == 0x540f) *(int *)arg = p->foreground;
        else p->foreground = *(int *)arg;
        return 0;
    }
    if (cmd == 0x5413 || cmd == 0x5414) { /* TIOCGWINSZ / TIOCSWINSZ */
        if (!user_range(m, arg, 8, cmd == 0x5413)) return -EFAULT;
        if (cmd == 0x5413) memcpy((void *)arg, &p->rows, 8);
        else if (memcmp(&p->rows, (void *)arg, 8)) {
            memcpy(&p->rows, (void *)arg, 8);
            foreground_signal(p, 28); /* SIGWINCH */
        }
        return 0;
    }
    if (cmd == 0x5401 || cmd == 0x5402 || cmd == 0x5403 || cmd == 0x5404 ||
        cmd == 0x802c542a || cmd == 0x402c542b || cmd == 0x402c542c || cmd == 0x402c542d) {
        bool get = cmd == 0x5401 || cmd == 0x802c542a;
        size_t size = cmd <= 0x5404 ? 36 : sizeof(p->termios);
        if (!user_range(m, arg, size, get)) return -EFAULT;
        if (get) memcpy((void *)arg, &p->termios, size);
        else {
            memcpy(&p->termios, (void *)arg, size);
            if (cmd == 0x5404 || cmd == 0x402c542d) p->input.count = 0;
            file_changed(f);
        }
        return 0;
    }
    return -ENOTTY;
}

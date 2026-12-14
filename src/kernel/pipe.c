#include "pipe.h"
#include "memory.h"
#include "string.h"
#include "task.h"

pipe_t *pipe_alloc(void) {
    pipe_t *p = (pipe_t *)kmalloc(sizeof(pipe_t));
    if (!p) return NULL;
    memset(p, 0, sizeof(pipe_t));
    p->read_pos     = 0;
    p->write_pos    = 0;
    p->refcount     = 1;
    p->read_closed  = false;
    p->write_closed = false;
    p->read_wait    = NULL;
    p->write_wait   = NULL;
    return p;
}

void pipe_ref(pipe_t *p) {
    if (p) p->refcount++;
}

void pipe_unref(pipe_t *p) {
    if (!p) return;
    p->refcount--;
    if (p->refcount <= 0) {
        kfree(p);
    }
}

/* Try to read from the pipe. Returns the number of bytes read, 0 for EOF
   (write end closed and buffer empty), or -1 if the call would block. */
int pipe_read(pipe_t *p, uint8_t *buf, uint32_t size) {
    if (!p || p->read_closed) return -1;
    uint32_t avail = p->write_pos - p->read_pos;
    if (avail == 0) {
        if (p->write_closed) return 0; /* EOF */
        return -1; /* no data (would block) */
    }
    if (size > avail) size = avail;
    uint32_t off = p->read_pos % PIPE_BUF_SIZE;
    uint32_t first = PIPE_BUF_SIZE - off;
    if (first > size) first = size;
    memcpy(buf, p->buf + off, first);
    if (size > first) {
        memcpy(buf + first, p->buf, size - first);
    }
    p->read_pos += size;
    wake_up(&p->write_wait); /* freed space: writers may proceed */
    return (int)size;
}

/* Try to write to the pipe. Returns the number of bytes written, or -1 if
   the call would block or the read end is gone (EPIPE). */
int pipe_write(pipe_t *p, const uint8_t *buf, uint32_t size) {
    if (!p || p->write_closed) return -1;
    if (p->read_closed) return -1; /* EPIPE: reader gone */
    uint32_t free = PIPE_BUF_SIZE - (p->write_pos - p->read_pos);
    if (free == 0) return -1; /* full (would block) */
    if (size > free) size = free;
    uint32_t off = p->write_pos % PIPE_BUF_SIZE;
    uint32_t first = PIPE_BUF_SIZE - off;
    if (first > size) first = size;
    memcpy(p->buf + off, buf, first);
    if (size > first) {
        memcpy(p->buf, buf + first, size - first);
    }
    p->write_pos += size;
    wake_up(&p->read_wait); /* data available: readers may proceed */
    return (int)size;
}

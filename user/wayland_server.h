/* One xdg toplevel, pool and buffer per connection. All object names are
 * supplied by the client and scoped to its connection. */
#ifndef WAYLAND_SERVER_H
#define WAYLAND_SERVER_H
#include "wayland_wire.h"

#define MAX_WIDTH 352
#define MAX_HEIGHT 224
struct client {
    struct stream input;
    uint32_t registry, bound[GLOBAL_COUNT], surface, xdg, toplevel, pool, buffer;
    uint32_t pending_frame, frame, configure;
#ifdef __x86_64__
    unsigned keyboard, pointer;
    bool minimized, entered, hovered;
#endif
    bool configured, attached, detach, mapped, dirty;
    char title[40];
    int x, y, width, height;
    uint32_t *memory, size, offset, stride, format, bw, bh;
    uint32_t image[MAX_WIDTH * MAX_HEIGHT];
};

static unsigned serial;
static bool new_id(struct client *c, unsigned id) {
#ifdef __x86_64__
    if (id == c->keyboard || id == c->pointer) return false;
#endif
    if (id <= 1 || id >= 0xff000000 || id == c->registry || id == c->surface ||
        id == c->xdg || id == c->toplevel || id == c->buffer || id == c->pool ||
        id == c->pending_frame || id == c->frame) return false;
    for (unsigned i = 0; i < GLOBAL_COUNT; i++)
        if (id == c->bound[i]) return false;
    return true;
}

static bool create_id(struct client *c, unsigned *slot, unsigned id) {
    if (*slot || !new_id(c, id)) return false;
    *slot = id;
    return true;
}

static bool delete_id(struct client *c, unsigned *slot) {
    unsigned id = *slot;
    *slot = 0;
    return SEND(c->input.fd, 1, 1, id);
}

static bool announce(struct client *c, unsigned registry) {
    if (!create_id(c, &c->registry, registry)) return false;
    for (unsigned i = 0; i < GLOBAL_COUNT; i++) {
        uint32_t event[16] = {registry, 0, i + 1};
        unsigned n = 3 + put_string(event + 3, globals[i]);
        event[n++] = 1;
        if (!send_words(c->input.fd, event, n)) return false;
    }
    return true;
}

static bool bind_global(struct client *c, uint32_t *p, unsigned n) {
    if (n < 7 || !p[2] || p[2] > GLOBAL_COUNT || p[n-2] != 1) return false;
    unsigned index = p[2] - 1, id = p[n-1];
    const char *name = get_string(p + 3, n - 5);
    if (!name || strcmp(name, globals[index]) || !create_id(c, &c->bound[index], id)) return false;
#ifdef __x86_64__
    if (index == SEAT) return SEND(c->input.fd, id, 0, 3);
#endif
    return index != SHM || (SEND(c->input.fd, id, 0, ARGB8888) && SEND(c->input.fd, id, 0, XRGB8888));
}

static void release_pool(struct client *c) {
    if (c->memory) munmap(c->memory, c->size);
    c->memory = NULL;
}

static bool create_pool(struct client *c, unsigned id, unsigned size) {
    if (!size || c->memory || !create_id(c, &c->pool, id)) return false;
    int fd = sys_recv_fd(c->input.fd);
    if (fd < 0) return false;
    void *mapping = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
    sys_close(fd);
    if (mapping == MAP_FAILED) return false;
    c->memory = mapping;
    c->size = size;
    return true;
}

static bool create_buffer(struct client *c, uint32_t *p) {
    unsigned offset = p[3], w = p[4], h = p[5], stride = p[6];
    if (!w || w > MAX_WIDTH || !h || h > MAX_HEIGHT || p[7] > XRGB8888 ||
        offset % 4 || stride % 4 || stride < w * 4 || offset >= c->size ||
        w * 4 > c->size - offset || h - 1 > (c->size - offset - w * 4) / stride ||
        !create_id(c, &c->buffer, p[2])) return false;
    c->offset = offset / 4;
    c->stride = stride / 4;
    c->bw = w;
    c->bh = h;
    c->format = p[7];
    return true;
}

static bool commit(struct client *c) {
    int fd = c->input.fd;
    if (!c->toplevel) return false;
    if (!c->configured && !c->configure) {
        if (c->attached) return false;
        c->configure = ++serial;
        /* Empty state array, client chooses its own size. */
        return SEND(fd, c->toplevel, 0, 0, 0, 0) && SEND(fd, c->xdg, 0, c->configure);
    }
    if (c->attached) {
        if (!c->configured) return false;
        c->attached = false;
        c->dirty = true;
        c->mapped = !c->detach;
        if (c->mapped) {
            c->width = c->bw;
            c->height = c->bh;
            /* Keep a private snapshot for exposure and window moves after release.
             * Full-buffer copy also covers all accumulated damage rectangles. */
            for (unsigned y = 0; y < c->bh; y++) {
                const uint32_t *src = c->memory + c->offset + y * c->stride;
                uint32_t *dst = c->image + y * c->bw;
                for (unsigned x = 0; x < c->bw; x++)
                    dst[x] = src[x] | (c->format == XRGB8888 ? 0xff000000 : 0);
            }
            if (!SEND(fd, c->buffer, 0)) return false;
        } else {
            c->configured = false;
        }
    }
    if (c->pending_frame) {
        c->frame = c->pending_frame;
        c->pending_frame = 0;
    }
    return true;
}

static bool dispatch(struct client *c, unsigned n) {
    uint32_t *p = c->input.data;
    unsigned id = p[0], op = p[1] & 0xffff;
    int fd = c->input.fd;
    if (!id) return false;
    if (id == 1) {
        if (n != 3) return false;
        if (op == 1) return announce(c, p[2]);
        return op == 0 && new_id(c, p[2]) && SEND(fd, p[2], 0, ++serial) && SEND(fd, 1, 1, p[2]);
    }
#ifdef __x86_64__
    if (id == c->bound[SEAT] && n == 3) {
        if (!op) return create_id(c, &c->pointer, p[2]);
        if (op != 1 || !create_id(c, &c->keyboard, p[2])) return false;
        int keymap = sys_memfd_create(1);
        if (keymap < 0) return false;
        bool ok = !sys_send_fd(fd, keymap) && SEND(fd, c->keyboard, 0, 0, 0);
        sys_close(keymap);
        return ok;
    }
#endif
    if (id == c->registry) return op == 0 && bind_global(c, p, n);
    if (id == c->bound[COMPOSITOR]) return op == 0 && n == 3 && create_id(c, &c->surface, p[2]);
    if (id == c->bound[SHM]) return op == 0 && n == 4 && create_pool(c, p[2], p[3]);
    if (id == c->pool) {
        if (!op && n == 8) return create_buffer(c, p);
        if (op != 1 || n != 2) return false;
        if (!c->buffer) release_pool(c);
        return delete_id(c, &c->pool);
    }
    if (id == c->buffer) {
        if (op || n != 2) return false;
        if (c->attached) c->detach = true;
        if (!c->pool) release_pool(c);
        return delete_id(c, &c->buffer);
    }
    if (id == c->bound[WM_BASE]) {
        if (op == 0 && n == 2 && !c->xdg) return delete_id(c, &c->bound[WM_BASE]);
        return op == 2 && n == 4 && c->surface && p[3] == c->surface && create_id(c, &c->xdg, p[2]);
    }
    if (id == c->xdg) {
        if (!op && n == 2 && !c->toplevel) return delete_id(c, &c->xdg);
        if (op == 1 && n == 3) return create_id(c, &c->toplevel, p[2]);
        if (op != 4 || n != 3 || !c->configure || p[2] != c->configure) return false;
        c->configured = true;
        c->configure = 0;
        return true;
    }
    if (id == c->toplevel) {
        if (!op && n == 2) {
            c->mapped = c->configured = false;
            c->configure = 0;
            c->dirty = true;
            return delete_id(c, &c->toplevel);
        }
        if (op != 2 && op != 3) return false;
        const char *value = get_string(p + 2, n - 2);
        if (!value) return false;
        if (op == 2) {
            strncpy(c->title, value, sizeof(c->title)-1);
            c->title[sizeof(c->title)-1] = 0;
            c->dirty = true;
        }
        return true;
    }
    if (id != c->surface) return false;
    switch (op) {
    case SURFACE_DESTROY:
        if (n != 2 || c->xdg) return false;
        c->attached = c->mapped = false;
        c->dirty = true;
        if (c->pending_frame && !delete_id(c, &c->pending_frame)) return false;
        if (c->frame && !delete_id(c, &c->frame)) return false;
        return delete_id(c, &c->surface);
    case SURFACE_ATTACH:
        if (n != 5 || (p[2] && p[2] != c->buffer) || p[3] || p[4]) return false;
        c->attached = true;
        c->detach = !p[2];
        return true;
    case SURFACE_DAMAGE: return n == 6;
    case SURFACE_FRAME: return n == 3 && !c->frame && create_id(c, &c->pending_frame, p[2]);
    case SURFACE_COMMIT: return n == 2 && commit(c);
    default: return false;
    }
}

static bool serve(struct client *c) {
    for (int budget = 0; budget < 32; budget++) {
        int n = receive(&c->input);
        if (!n) return true;
        if (n == -EPIPE) return false;
        if (n < 0 || !dispatch(c, n)) {
            uint32_t error[16] = {1, 0, c->input.data[0], 1};
            unsigned words = 4 + put_string(error + 4, "invalid or unsupported request");
            send_words(c->input.fd, error, words);
            return false;
        }
        consume(&c->input, n);
    }
    return true;
}
#endif

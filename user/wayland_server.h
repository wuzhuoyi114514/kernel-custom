/* Shared wl_shm/xdg-shell dispatcher for the native compositors. */
#ifndef WAYLAND_SERVER_H
#define WAYLAND_SERVER_H
#include "wayland_wire.h"
#ifdef __x86_64__
#include <seat_keymap.h>
#define MAX_WIDTH 1024
#define MAX_HEIGHT 768
#else
#define MAX_WIDTH 352
#define MAX_HEIGHT 224
#endif
#define POOLS 4
#define BUFFERS 8
#define REGIONS 8
struct wl_pool {
    unsigned id, size, refs;
    int fd;
    uint32_t *memory;
};
struct wl_buffer {
    unsigned id, offset, stride, width, height, format;
    struct wl_pool *pool;
};
struct client {
    struct stream input;
    uint32_t registry, bound[GLOBAL_COUNT], surface, xdg, toplevel;
    uint32_t pending_frame, frame, configure;
    struct wl_pool pools[POOLS];
    struct wl_buffer buffers[BUFFERS], *attached_buffer;
    unsigned regions[REGIONS];
#ifdef __x86_64__
    unsigned keyboard, pointer, keyboard_version, pointer_version, seat_version;
    bool minimized, entered, hovered;
    uint32_t *image;
    unsigned image_size;
#else
    uint32_t image[MAX_WIDTH * MAX_HEIGHT];
#endif
    bool configured, attached, detach, mapped, dirty;
    char title[80];
    int x, y, width, height;
};
static unsigned serial;
#ifdef __x86_64__
static unsigned output_width = 1024, output_height = 768;
#endif
static bool new_id(struct client *c, unsigned id) {
#ifdef __x86_64__
    if (id == c->keyboard || id == c->pointer) return false;
#endif
    if (id <= 1 || id >= 0xff000000 || id == c->registry || id == c->surface ||
        id == c->xdg || id == c->toplevel || id == c->pending_frame || id == c->frame) return false;
    for (unsigned i = 0; i < GLOBAL_COUNT; i++) if (id == c->bound[i]) return false;
    for (unsigned i = 0; i < POOLS; i++) if (id == c->pools[i].id) return false;
    for (unsigned i = 0; i < BUFFERS; i++) if (id == c->buffers[i].id) return false;
    for (unsigned i = 0; i < REGIONS; i++) if (id == c->regions[i]) return false;
    return true;
}
static bool create_id(struct client *c, unsigned *slot, unsigned id) {
    if (*slot || !new_id(c, id)) return false;
    *slot = id; return true;
}
static bool delete_id(struct client *c, unsigned *slot) {
    unsigned id = *slot; *slot = 0;
    return SEND(c->input.fd, 1, 1, id);
}
static bool announce(struct client *c, unsigned registry) {
    if (!create_id(c, &c->registry, registry)) return false;
    for (unsigned i = 0; i < GLOBAL_COUNT; i++) {
        uint32_t event[16] = {registry, 0, i + 1};
        unsigned n = 3 + put_string(event + 3, globals[i]);
#ifdef __x86_64__
        event[n++] = i == SEAT ? 5 : 1;
#else
        event[n++] = 1;
#endif
        if (!send_words(c->input.fd, event, n)) return false;
    }
    return true;
}
static bool bind_global(struct client *c, uint32_t *p, unsigned n) {
    if (n < 7 || !p[2] || p[2] > GLOBAL_COUNT) return false;
    unsigned index = p[2] - 1, id = p[n-1];
    unsigned version = p[n-2];
#ifdef __x86_64__
    if (!version || version > (index == SEAT ? 5u : 1u)) return false;
#else
    if (version != 1) return false;
#endif
    const char *name = get_string(p + 3, n - 5);
    if (!name || strcmp(name, globals[index]) || !create_id(c, &c->bound[index], id)) return false;
#ifdef __x86_64__
    if (index == SEAT) {
        c->seat_version = version;
        if (version >= 2) {
            uint32_t event[8] = {id, 1};
            unsigned words = 2 + put_string(event + 2, "seat0");
            if (!send_words(c->input.fd, event, words)) return false;
        }
        return SEND(c->input.fd, id, 0, 3);
    }
    if (index == OUTPUT) {
        uint32_t event[32] = {id, 0, 0, 0, 270, 203, 0};
        unsigned size = 7 + put_string(event + 7, "AkaOS");
        size += put_string(event + size, "Desktop"); event[size++] = 0;
        return send_words(c->input.fd, event, size) &&
               SEND(c->input.fd, id, 1, 3, output_width, output_height, 25000);
    }
#endif
    return index != SHM || (SEND(c->input.fd, id, 0, ARGB8888) && SEND(c->input.fd, id, 0, XRGB8888));
}
static void free_pool(struct wl_pool *pool) {
    if (!pool->memory || pool->id || pool->refs) return;
    munmap(pool->memory, pool->size); sys_close(pool->fd);
    memset(pool, 0, sizeof(*pool));
}
static void free_buffer(struct wl_buffer *buffer) {
    if (!buffer->pool) return;
    struct wl_pool *pool = buffer->pool;
    pool->refs--; memset(buffer, 0, sizeof(*buffer)); free_pool(pool);
}
static void release_pool(struct client *c) {
    for (unsigned i = 0; i < BUFFERS; i++) free_buffer(&c->buffers[i]);
    for (unsigned i = 0; i < POOLS; i++) { c->pools[i].id = 0; free_pool(&c->pools[i]); }
#ifdef __x86_64__
    if (c->image) munmap(c->image, c->image_size);
    c->image = NULL; c->image_size = 0;
#endif
}
static bool create_pool(struct client *c, unsigned id, unsigned size) {
    if (!size || size > 16 * 1024 * 1024 || !new_id(c, id)) return false;
    struct wl_pool *pool = NULL;
    for (unsigned i = 0; i < POOLS; i++) if (!c->pools[i].memory) {pool = &c->pools[i]; break;}
    if (!pool) return false;
    int fd = sys_recv_fd(c->input.fd);
    if (fd < 0) return false;
    void *memory = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
    if (memory == MAP_FAILED) { sys_close(fd); return false; }
    *pool = (struct wl_pool){.id=id, .size=size, .fd=fd, .memory=memory};
    return true;
}
static bool create_buffer(struct client *c, uint32_t *p) {
    struct wl_pool *pool = NULL;
    for (unsigned i = 0; i < POOLS; i++) if (c->pools[i].id && c->pools[i].id == p[0]) pool = &c->pools[i];
    unsigned offset = p[3], w = p[4], h = p[5], stride = p[6];
    if (!pool || !w || w > MAX_WIDTH || !h || h > MAX_HEIGHT || p[7] > XRGB8888 ||
        offset % 4 || stride % 4 || stride < w * 4 || offset >= pool->size ||
        w * 4 > pool->size - offset || h - 1 > (pool->size - offset - w * 4) / stride ||
        !new_id(c, p[2])) return false;
    for (unsigned i = 0; i < BUFFERS; i++) if (!c->buffers[i].pool) {
        c->buffers[i] = (struct wl_buffer){p[2], offset / 4, stride / 4, w, h, p[7], pool};
        pool->refs++; return true;
    }
    return false;
}
static bool commit(struct client *c) {
    int fd = c->input.fd;
    if (!c->toplevel) return false;
    if (!c->configured && !c->configure) {
        if (c->attached && !c->detach) return false;
        c->configure = ++serial;
        return SEND(fd, c->toplevel, 0, 0, 0, 0) && SEND(fd, c->xdg, 0, c->configure);
    }
    if (c->attached) {
        if (!c->configured) return false;
        c->attached = false; c->dirty = true; c->mapped = !c->detach;
        struct wl_buffer *buffer = c->attached_buffer; c->attached_buffer = NULL;
        if (c->mapped) {
            if (!buffer || !buffer->pool) return false;
#ifdef __x86_64__
            unsigned size = buffer->width * buffer->height * 4;
            if (size > c->image_size) {
                void *image = mmap(NULL, size, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
                if (image == MAP_FAILED) return false;
                if (c->image) munmap(c->image, c->image_size);
                c->image = image; c->image_size = size;
            }
#endif
            c->width = buffer->width; c->height = buffer->height;
            for (unsigned y = 0; y < buffer->height; y++) {
                const uint32_t *src = buffer->pool->memory + buffer->offset + y * buffer->stride;
                uint32_t *dst = c->image + y * buffer->width;
                for (unsigned x = 0; x < buffer->width; x++)
                    dst[x] = src[x] | (buffer->format == XRGB8888 ? 0xff000000 : 0);
            }
            if (buffer->id && !SEND(fd, buffer->id, 0)) return false;
        } else c->configured = false;
        if (buffer && !buffer->id) free_buffer(buffer);
    }
    if (c->pending_frame) { c->frame = c->pending_frame; c->pending_frame = 0; }
    return true;
}
static bool dispatch(struct client *c, unsigned n) {
    uint32_t *p = c->input.data; unsigned id = p[0], op = p[1] & 0xffff;
    int fd = c->input.fd;
    if (!id) return false;
    if (id == 1) {
        if (n != 3) return false;
        if (op == 1) return announce(c, p[2]);
        return op == 0 && new_id(c, p[2]) && SEND(fd, p[2], 0, ++serial) && SEND(fd, 1, 1, p[2]);
    }
#ifdef __x86_64__
    if (id == c->bound[SEAT]) {
        if (op == 3 && n == 2 && c->seat_version >= 5)
            return delete_id(c, &c->bound[SEAT]);
        if (n != 3) return false;
        if (!op) {
            if (!create_id(c, &c->pointer, p[2])) return false;
            c->pointer_version = c->seat_version;
            return true;
        }
        if (op != 1 || !create_id(c, &c->keyboard, p[2])) return false;
        c->keyboard_version = c->seat_version;
        int keymap = sys_memfd_create(sizeof seat_keymap);
        if (keymap < 0) return false;
        void *memory = mmap(NULL, sizeof seat_keymap, PROT_READ|PROT_WRITE, MAP_SHARED, keymap, 0);
        bool ok = memory != MAP_FAILED;
        if (ok) { memcpy(memory, seat_keymap, sizeof seat_keymap); munmap(memory, sizeof seat_keymap); }
        ok = ok && !sys_send_fd(fd, keymap) && SEND(fd, c->keyboard, 0, 1, sizeof seat_keymap);
        sys_close(keymap);
        /* The native console already generates repeat keystrokes. */
        return ok && (c->keyboard_version < 4 || SEND(fd, c->keyboard, 5, 0, 0));
    }
    if (id == c->keyboard && !op && n == 2 && c->keyboard_version >= 3) {
        c->entered = false;
        return delete_id(c, &c->keyboard);
    }
    if (id == c->pointer) {
        if (op == 1 && n == 2 && c->pointer_version >= 3) {
            c->hovered = false;
            return delete_id(c, &c->pointer);
        }
        return !op && n == 6; /* Cursor surface is optional. */
    }
#endif
    if (id == c->registry) return op == 0 && bind_global(c, p, n);
    if (id == c->bound[COMPOSITOR]) {
        if (n != 3) return false;
        if (op == 0) return create_id(c, &c->surface, p[2]);
        if (op != 1) return false;
        for (unsigned i = 0; i < REGIONS; i++)
            if (!c->regions[i]) return create_id(c, &c->regions[i], p[2]);
        return false;
    }
    for (unsigned i = 0; i < REGIONS; i++) if (id == c->regions[i]) {
        if (op == 0 && n == 2) return delete_id(c, &c->regions[i]);
        return (op == 1 || op == 2) && n == 6 && (int)p[4] > 0 && (int)p[5] > 0;
    }
    if (id == c->bound[SHM]) return op == 0 && n == 4 && create_pool(c, p[2], p[3]);
    for (unsigned i = 0; i < POOLS; i++) if (id == c->pools[i].id) {
        struct wl_pool *pool = &c->pools[i];
        if (!op && n == 8) return create_buffer(c, p);
        if (op == 1 && n == 2) {
            bool ok = delete_id(c, &pool->id); free_pool(pool); return ok;
        }
        if (op == 2 && n == 3 && p[2] >= pool->size && p[2] <= 16 * 1024 * 1024) {
            void *memory = mmap(NULL, p[2], PROT_READ, MAP_SHARED, pool->fd, 0);
            if (memory == MAP_FAILED) return false;
            munmap(pool->memory, pool->size); pool->memory = memory; pool->size = p[2]; return true;
        }
        return false;
    }
    for (unsigned i = 0; i < BUFFERS; i++) if (id == c->buffers[i].id) {
        struct wl_buffer *buffer = &c->buffers[i];
        if (op || n != 2) return false;
        bool ok = delete_id(c, &buffer->id);
        if (buffer != c->attached_buffer) free_buffer(buffer);
        return ok;
    }
    if (id == c->bound[WM_BASE]) {
        if (op == 0 && n == 2 && !c->xdg) return delete_id(c, &c->bound[WM_BASE]);
        if (op == 3 && n == 3) return true; /* pong */
        return op == 2 && n == 4 && c->surface && p[3] == c->surface && create_id(c, &c->xdg, p[2]);
    }
    if (id == c->xdg) {
        if (!op && n == 2 && !c->toplevel) return delete_id(c, &c->xdg);
        if (op == 1 && n == 3) return create_id(c, &c->toplevel, p[2]);
        if (op == 3 && n == 6) return (int)p[4] > 0 && (int)p[5] > 0;
        if (op != 4 || n != 3 || !c->configure || p[2] != c->configure) return false;
        c->configured = true; c->configure = 0; return true;
    }
    if (id == c->toplevel) {
        if (!op && n == 2) {
            c->mapped = c->configured = false; c->configure = 0; c->dirty = true;
            return delete_id(c, &c->toplevel);
        }
        if ((op == 7 || op == 8) && n == 4) return (int)p[2] >= 0 && (int)p[3] >= 0;
        if (op == 1 && n == 3 && !p[2]) return true;
        if (op != 2 && op != 3) return false;
        const char *value = get_string(p + 2, n - 2);
        if (!value) return false;
        if (op == 2) {
            strncpy(c->title, value, sizeof(c->title)-1); c->title[sizeof(c->title)-1] = 0; c->dirty = true;
        }
        return true;
    }
    if (id != c->surface) return false;
    switch (op) {
    case SURFACE_DESTROY:
        if (n != 2 || c->xdg) return false;
        c->attached = c->mapped = false; c->dirty = true;
        if (c->attached_buffer && !c->attached_buffer->id) free_buffer(c->attached_buffer);
        c->attached_buffer = NULL;
        if (c->pending_frame && !delete_id(c, &c->pending_frame)) return false;
        if (c->frame && !delete_id(c, &c->frame)) return false;
        return delete_id(c, &c->surface);
    case SURFACE_ATTACH: {
        if (n != 5 || p[3] || p[4]) return false;
        struct wl_buffer *buffer = NULL;
        if (p[2]) {
            for (unsigned i = 0; i < BUFFERS; i++) if (c->buffers[i].id == p[2]) buffer = &c->buffers[i];
            if (!buffer) return false;
        }
        if (c->attached_buffer && !c->attached_buffer->id) free_buffer(c->attached_buffer);
        c->attached_buffer = buffer; c->attached = true; c->detach = !p[2]; return true;
    }
    case SURFACE_DAMAGE: return n == 6;
    case 4: case 5:
        if (n != 3) return false;
        if (!p[2]) return true;
        for (unsigned i = 0; i < REGIONS; i++) if (p[2] == c->regions[i]) return true;
        return false;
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
            uint32_t error[24] = {1, 0, c->input.data[0], 1};
            unsigned words = 4 + put_string(error + 4, "invalid or unsupported request");
            send_words(c->input.fd, error, words); return false;
        }
        consume(&c->input, n);
    }
    return true;
}
#endif

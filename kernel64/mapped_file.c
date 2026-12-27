/* One cache reference per (root inode, file page). Other references are
 * ordinary shared PTEs, including those copied by fork. The kernel lock
 * protects this table and serializes filesystem operations. */
#include "files.h"
#include <ext2.h>

struct mapped_page {
    struct mapped_page *next;
    unsigned ino, offset, length;
    bool writable;
    void *data;
};
static struct mapped_page *buckets[128];
static unsigned cached;

static struct mapped_page **bucket(unsigned ino, unsigned off) {
    return &buckets[(ino + off / PAGE) % COUNT(buckets)];
}
static struct mapped_page *find(unsigned ino, unsigned off) {
    for (struct mapped_page *p = *bucket(ino, off); p; p = p->next)
        if (p->ino == ino && p->offset == DOWN(off)) return p;
    return NULL;
}
bool file_mapped(unsigned ino) {
    if (!cached) return false;
    for (unsigned i = 0; i < COUNT(buckets); i++)
        for (struct mapped_page *p = buckets[i]; p; p = p->next)
            if (p->ino == ino) return true;
    return false;
}
void *map_disk_page(vfs_node_t *node, unsigned off, bool writable) {
    struct mapped_page *p = find(node->internal_id, off);
    if (!p) {
        p = kcalloc(1, sizeof *p);
        if (!p) return NULL;
        p->data = alloc_user_page();
        p->ino = node->internal_id;
        p->offset = off;
        p->length = MIN(PAGE, node->size - off);
        if (!p->data || ext2_vfs_read(node, off, p->length, p->data) != (int)p->length) {
            if (p->data) page_put(p->data);
            kfree(p);
            return NULL;
        }
        struct mapped_page **head = bucket(p->ino, off);
        p->next = *head;
        *head = p;
        cached++;
    }
    p->writable |= writable;
    page_ref(p->data);
    return p->data;
}

/* Compare before writing: an untouched sparse mapping must not allocate
 * blocks. Retain the cache reference if writeback fails, so sync can retry. */
static bool writeback(struct mapped_page *p) {
    if (!p->writable) return true;
    static uint8_t disk[PAGE];
    vfs_node_t node = {.internal_id = p->ino};
    if (ext2_vfs_read(&node, p->offset, p->length, disk) != (int)p->length) return false;
    for (unsigned i = 0; i < p->length; i++)
        if (disk[i] != ((uint8_t *)p->data)[i])
            return ext2_write_file(p->ino, p->offset, p->length, p->data) == (int)p->length;
    return true;
}
bool flush_mappings(unsigned ino, bool unused_only) {
    if (!cached) return true;
    bool ok = true;
    for (unsigned i = 0; i < COUNT(buckets); i++) {
        struct mapped_page **at = &buckets[i];
        while (*at) {
            struct mapped_page *p = *at;
            bool last = page_refs(p->data) == 1;
            if ((!ino || ino == p->ino) && (last || !unused_only)) {
                if (!writeback(p)) ok = false;
                else if (last) {
                    *at = p->next;
                    page_put(p->data);
                    kfree(p);
                    cached--;
                    continue;
                }
            }
            at = &p->next;
        }
    }
    return ok;
}

/* Keep read/pread and write/pwrite coherent with live shared mappings. */
int disk_transfer(vfs_node_t *node, unsigned off, unsigned n, uint8_t *buf, bool write) {
    unsigned ino = node->internal_id;
    if (!file_mapped(ino))
        return write ? ext2_write_file(ino, off, n, buf) : ext2_vfs_read(node, off, n, buf);
    fill(node, ino);
    if (write && (off > node->size || n > node->size - off)) return -EBUSY;
    if (off >= node->size) return 0;
    n = MIN(n, node->size - off);
    unsigned done = 0;
    while (done < n) {
        unsigned len = MIN(n - done, PAGE - off % PAGE);
        struct mapped_page *p = find(ino, off);
        uint8_t *data = p ? (uint8_t *)p->data + off % PAGE : NULL;
        int rc;
        if (write) {
            rc = ext2_write_file(ino, off, len, buf);
            if (p && rc > 0) memmove(data, buf, rc);
        } else if (p) {
            memmove(buf, data, len);
            rc = len;
        } else rc = ext2_vfs_read(node, off, len, buf);
        if (rc <= 0) return done ? (int)done : rc;
        done += rc;
        if ((unsigned)rc < len) break;
        off += rc;
        buf += rc;
    }
    return done;
}

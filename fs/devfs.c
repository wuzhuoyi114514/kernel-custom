#include "devfs.h"
#include "vfs.h"
#include "mount.h"
#include "debug.h"
#include "memory.h"
#include "string.h"
#include "vga.h"
#include "tty.h"
#include "mouse.h"
#include "fb.h"
#include "fbcon.h"
#include "disk.h"
#include "../include/dmesg.h"
#include "dirent.h"

typedef struct {
    char          name[DEVFS_NAME_MAX + 1];
    devfs_read_fn  read;
    devfs_write_fn write;
    void          *priv;
    uint32_t       size;
} devfs_device_t;

static devfs_device_t g_devices[DEVFS_MAX_DEVICES];
static uint32_t       g_device_count = 0;

void devfs_register_device(const char *name, devfs_read_fn read,
                           devfs_write_fn write, void *priv, uint32_t size) {
    if (g_device_count >= DEVFS_MAX_DEVICES) return;
    devfs_device_t *d = &g_devices[g_device_count];
    strncpy(d->name, name, DEVFS_NAME_MAX);
    d->name[DEVFS_NAME_MAX] = '\0';
    d->read  = read;
    d->write = write;
    d->priv  = priv;
    d->size  = size;
    g_device_count++;
}

/* ---- device callbacks ---- */

static int null_read(uint32_t offset, uint32_t size, uint8_t *buf, void *priv) {
    (void)offset; (void)size; (void)buf; (void)priv;
    return 0;
}

static int null_write(uint32_t offset, uint32_t size, const uint8_t *buf, void *priv) {
    (void)offset; (void)buf; (void)priv;
    return (int)size;
}

static int zero_read(uint32_t offset, uint32_t size, uint8_t *buf, void *priv) {
    (void)offset; (void)priv;
    memset(buf, 0, size);
    return (int)size;
}

static int zero_write(uint32_t offset, uint32_t size, const uint8_t *buf, void *priv) {
    (void)offset; (void)buf; (void)priv;
    return (int)size;
}

static int full_read(uint32_t offset, uint32_t size, uint8_t *buf, void *priv) {
    (void)offset; (void)priv;
    memset(buf, 0, size);
    return (int)size;
}

static int full_write(uint32_t offset, uint32_t size, const uint8_t *buf, void *priv) {
    (void)offset; (void)buf; (void)priv;
    (void)size;
    return -1;
}

static int dev_tty_read(uint32_t offset, uint32_t size, uint8_t *buf, void *priv) {
    (void)offset; (void)priv;
    if (size == 0) return 0;
    if (size == 1) {
        buf[0] = (uint8_t)tty_read_raw();
        return 1;
    }
    return tty_read((char *)buf, (int)size);
}

static int dev_tty_write(uint32_t offset, uint32_t size, const uint8_t *buf, void *priv) {
    (void)offset; (void)priv;
    tty_write((const char *)buf, (int)size);
    return (int)size;
}

static int dev_mouse_read(uint32_t offset, uint32_t size, uint8_t *buf, void *priv) {
    (void)offset; (void)priv;
    if (size < sizeof(struct mouse_event)) return -1;
    struct mouse_event ev;
    if (mouse_event_pop(&ev) != 0) return -1;
    memcpy(buf, &ev, sizeof(struct mouse_event));
    return sizeof(struct mouse_event);
}

static int dev_fb_read(uint32_t offset, uint32_t size, uint8_t *buf, void *priv) {
    (void)priv;
    if (!fb_is_ready()) return -1;
    uint8_t *base  = fb_get_base();
    uint32_t fb_sz = fb_get_pitch() * fb_get_height();
    if (offset >= fb_sz) return 0;
    if (offset + size > fb_sz) size = fb_sz - offset;
    memcpy(buf, base + offset, size);
    return (int)size;
}

static int dev_fb_write(uint32_t offset, uint32_t size, const uint8_t *buf, void *priv) {
    (void)priv;
    if (!fb_is_ready()) return -1;
    uint8_t *base  = fb_get_base();
    uint32_t fb_sz = fb_get_pitch() * fb_get_height();
    if (offset >= fb_sz) return -1;
    if (offset + size > fb_sz) size = fb_sz - offset;
    fbcon_invalidate();
    memcpy(base + offset, buf, size);
    return (int)size;
}

static int dev_disk_read(uint32_t offset, uint32_t size, uint8_t *buf, void *priv) {
    uint32_t drive = (uint32_t)priv;
    if (offset % 512 != 0 || size % 512 != 0) return -1;
    if (!disk_read_ex(drive, offset / 512, buf, size / 512)) return -1;
    return (int)size;
}

static int dev_disk_write(uint32_t offset, uint32_t size, const uint8_t *buf, void *priv) {
    uint32_t drive = (uint32_t)priv;
    if (offset % 512 != 0 || size % 512 != 0) return -1;
    if (!disk_write_ex(drive, offset / 512, buf, size / 512)) return -1;
    return (int)size;
}

static int dev_kmsg_read(uint32_t offset, uint32_t size, uint8_t *buf, void *priv) {
    (void)priv;
    if (offset >= dmesg_total()) return 0;
    uint32_t avail = dmesg_total() - offset;
    uint32_t toread = (size < avail) ? size : avail;
    dmesg_read((char *)buf, toread, offset);
    return (int)toread;
}

/* ---- VFS operations ---- */

static bool devfs_lookup(vfs_node_t *parent, const char *name, vfs_node_t *out) {
    if (strcmp(name, ".") == 0)  { *out = *parent; return true; }
    if (strcmp(name, "..") == 0) { *out = *parent; return true; }

    for (uint32_t i = 0; i < g_device_count; i++) {
        if (strcmp(g_devices[i].name, name) == 0) {
            memset(out, 0, sizeof(*out));
            out->fs          = parent->fs;
            out->internal_id = i + 1;
            out->type        = VFS_TYPE_CHAR;
            out->size        = g_devices[i].size;
            out->mode        = 0020666;
            strncpy(out->name, name, VFS_NAME_MAX);
            return true;
        }
    }
    return false;
}

static int devfs_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buf) {
    if (node->internal_id == 0) return -1;
    uint32_t idx = node->internal_id - 1;
    if (idx >= g_device_count) return -1;
    if (!g_devices[idx].read) return -1;

    /* kmsg reports a live size so fd-based readers see EOF once the
       whole ring buffer has been consumed. */
    if (strcmp(g_devices[idx].name, "kmsg") == 0) {
        node->size = dmesg_total();
    }

    return g_devices[idx].read(offset, size, buf, g_devices[idx].priv);
}

static int devfs_write(vfs_node_t *node, uint32_t offset, uint32_t size, const uint8_t *buf) {
    if (node->internal_id == 0) return -1;
    uint32_t idx = node->internal_id - 1;
    if (idx >= g_device_count) return -1;
    if (!g_devices[idx].write) return -1;
    return g_devices[idx].write(offset, size, buf, g_devices[idx].priv);
}

static bool devfs_ls(vfs_node_t *node) {
    if (node->internal_id != 0) return false;

    for (uint32_t i = 0; i < g_device_count; i++) {
        serial_puts("[ls] devfs entry=");
        serial_puts(g_devices[i].name);
        serial_puts("\n");
        vga_puts("      ");
        vga_puts(g_devices[i].name);
        vga_puts("\n");
    }
    return true;
}

static bool devfs_readdir(vfs_node_t *node, uint32_t *cookie, struct dirent *out) {
    if (!node || node->internal_id != 0 || !cookie || !out) return false;
    uint32_t idx = *cookie;
    if (idx >= g_device_count) return false;

    memset(out, 0, sizeof(*out));
    out->d_ino = idx + 1;
    out->d_type = 0; /* DT_UNKNOWN */
    uint32_t len = (uint32_t)strlen(g_devices[idx].name);
    if (len > 255) len = 255;
    memcpy(out->d_name, g_devices[idx].name, len);
    out->d_name[len] = '\0';
    out->d_reclen = (uint16_t)(sizeof(struct dirent) - 256 + len + 1);
    out->d_off = idx + 1;
    *cookie = idx + 1;
    return true;
}

static vfs_filesystem_ops_t devfs_ops = {
    .lookup = devfs_lookup,
    .read   = devfs_read,
    .write  = devfs_write,
    .ls     = devfs_ls,
    .readdir = devfs_readdir,
};

/* ---- mount callback ---- */

static vfs_fs_type_t g_devfs_type;

static bool devfs_mount(vfs_fs_type_t *self, const char *dev,
                        uint32_t flags, vfs_filesystem_t **out_fs,
                        vfs_node_t *out_root) {
    (void)self; (void)dev; (void)flags;

    vfs_filesystem_t *fs = kmalloc(sizeof(vfs_filesystem_t));
    if (!fs) return false;
    memset(fs, 0, sizeof(*fs));
    fs->name         = "devfs";
    fs->ops          = &devfs_ops;
    fs->private_data = NULL;

    memset(out_root, 0, sizeof(*out_root));
    out_root->fs          = fs;
    out_root->internal_id = 0;
    out_root->type        = VFS_TYPE_DIR;
    out_root->mode        = 0040755;
    strncpy(out_root->name, "dev", 4);

    *out_fs = fs;
    return true;
}

void devfs_register(void) {
    devfs_register_device("null",  null_read,  null_write,  NULL, 0);
    devfs_register_device("zero",  zero_read,  zero_write,  NULL, 0);
    devfs_register_device("full",  full_read,  full_write,  NULL, 0);
    devfs_register_device("tty",   dev_tty_read, dev_tty_write, NULL, 0);
    devfs_register_device("mouse", dev_mouse_read, NULL, NULL, sizeof(struct mouse_event));

    {
        uint32_t fb_sz = 0;
        if (fb_is_ready()) {
            fb_sz = fb_get_pitch() * fb_get_height();
        }
        devfs_register_device("fb", dev_fb_read, dev_fb_write, NULL, fb_sz);
    }

    /* Expose every ATA drive that responds as /dev/sda, /dev/sdb, ... */
    static const char *disk_suffix = "abcd";
    for (uint32_t d = 0; d < 4; d++) {
        if (!disk_drive_present(d)) continue;
        char name[8];
        name[0] = 's'; name[1] = 'd'; name[2] = disk_suffix[d]; name[3] = '\0';
        devfs_register_device(name, dev_disk_read, dev_disk_write, (void *)d, 0);
        dbg_kv("devfs", "disk", d);
    }

    devfs_register_device("kmsg", dev_kmsg_read, NULL, NULL, DMESG_BUF_SIZE);
    g_devfs_type.name  = "devfs";
    g_devfs_type.mount = devfs_mount;
    g_devfs_type.next  = NULL;
    vfs_register_fs_type(&g_devfs_type);

    dbg_msg("devfs", "registered with devices");
}

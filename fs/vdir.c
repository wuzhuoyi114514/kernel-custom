#include "vdir.h"
#include "mount.h"
#include "memory.h"
#include "string.h"
#include "vga.h"
#include "debug.h"
#include "shell_state.h"

#define VDIR_MAX 64

typedef struct {
    char path[SHELL_CWD_PATH_MAX];
    bool used;
} vdir_t;

static vdir_t g_vdirs[VDIR_MAX];

/* ---- helpers ---- */

static int vdir_find(const char *path) {
    for (int i = 0; i < VDIR_MAX; i++) {
        if (g_vdirs[i].used && strcmp(g_vdirs[i].path, path) == 0)
            return i;
    }
    return -1;
}

static int vdir_alloc(const char *path) {
    for (int i = 0; i < VDIR_MAX; i++) {
        if (!g_vdirs[i].used) {
            strncpy(g_vdirs[i].path, path, sizeof(g_vdirs[i].path) - 1);
            g_vdirs[i].path[sizeof(g_vdirs[i].path) - 1] = '\0';
            g_vdirs[i].used = true;
            return i;
        }
    }
    return -1;
}

static void vdir_parent(const char *path, char *out) {
    int len = strlen(path);
    if (len <= 1) { out[0] = '/'; out[1] = '\0'; return; }
    int last = -1;
    for (int i = 0; i < len; i++) if (path[i] == '/') last = i;
    if (last <= 0) { out[0] = '/'; out[1] = '\0'; return; }
    int n = 0;
    for (int i = 0; i < last; i++) out[n++] = path[i];
    out[n] = '\0';
}

static void vdir_join(const char *parent, const char *name, char *out) {
    int plen = strlen(parent);
    int i = 0;
    for (; i < plen && i < SHELL_CWD_PATH_MAX - 1; i++) out[i] = parent[i];
    if (i < SHELL_CWD_PATH_MAX - 2 && !(plen == 1 && parent[0] == '/')) {
        out[i++] = '/';
    }
    for (int j = 0; name[j] && i < SHELL_CWD_PATH_MAX - 1; j++) out[i++] = name[j];
    out[i] = '\0';
}

/* ---- vdir filesystem ---- */

static vfs_filesystem_ops_t g_vdir_ops;
vfs_filesystem_t g_vdir_fs = {
    .name = "vdir",
    .ops = &g_vdir_ops,
    .private_data = NULL,
};

static vfs_node_t vdir_make_node(int idx) {
    vfs_node_t n;
    memset(&n, 0, sizeof(n));
    n.fs          = &g_vdir_fs;
    n.internal_id = (uint32_t)idx;
    n.type        = VFS_TYPE_DIR;
    n.mode        = 0040755;
    const char *path  = g_vdirs[idx].path;
    const char *slash = path;
    for (const char *s = path; *s; s++) if (*s == '/') slash = s;
    strncpy(n.name, slash + 1, VFS_NAME_MAX);
    n.name[VFS_NAME_MAX] = '\0';
    return n;
}

bool vfs_vdir_resolve(const char *abs_path, vfs_node_t *out) {
    int idx = vdir_find(abs_path);
    if (idx < 0) return false;
    *out = vdir_make_node(idx);
    return true;
}

void vfs_vdir_register(const char *path) {
    if (!path || path[0] != '/') return;

    char cur[SHELL_CWD_PATH_MAX];
    cur[0] = '/'; cur[1] = '\0';

    const char *p = path + 1;
    char comp[VFS_NAME_MAX + 1];
    while (*p) {
        int i = 0;
        while (*p && *p != '/' && i < VFS_NAME_MAX) comp[i++] = *p++;
        comp[i] = '\0';
        if (*p == '/') p++;
        if (comp[0] == '\0') continue;

        char next[SHELL_CWD_PATH_MAX];
        vdir_join(cur, comp, next);
        if (vdir_find(next) < 0) vdir_alloc(next);
        strncpy(cur, next, sizeof(cur) - 1);
        cur[sizeof(cur) - 1] = '\0';
    }
}

void vfs_vdir_list(const char *prefix) {
    uint32_t plen = strlen(prefix);
    if (plen == 0) { prefix = "/"; plen = 1; }

    for (int i = 0; i < VDIR_MAX; i++) {
        if (!g_vdirs[i].used) continue;
        const char *p = g_vdirs[i].path;
        if (strncmp(p, prefix, plen) != 0) continue;
        const char *rest = p + plen;
        if (*rest == '/') rest++;
        if (*rest == '\0' || strchr(rest, '/') != NULL) continue;

        /* Don't double-list entries that are real mount points. */
        mount_entry_t *me = vfs_mount_lookup(p);
        if (me && strcmp(me->mountpoint, p) == 0) continue;

        vga_puts("      ");
        vga_puts(rest);
        vga_puts("\n");
        serial_puts("[ls] vdir entry=");
        serial_puts(rest);
        serial_puts("\n");
    }
}

static bool vdir_lookup(vfs_node_t *parent, const char *name, vfs_node_t *out) {
    if (strcmp(name, ".") == 0)  { *out = *parent; return true; }
    if (strcmp(name, "..") == 0) {
        char ppath[SHELL_CWD_PATH_MAX];
        vdir_parent(g_vdirs[parent->internal_id].path, ppath);
        if (vfs_vdir_resolve(ppath, out)) return true;
        *out = g_root_node;
        return true;
    }

    char child[SHELL_CWD_PATH_MAX];
    vdir_join(g_vdirs[parent->internal_id].path, name, child);

    mount_entry_t *me = vfs_mount_lookup(child);
    if (me && strcmp(me->mountpoint, child) == 0) {
        *out = me->root;
        return true;
    }

    int idx = vdir_find(child);
    if (idx >= 0) {
        *out = vdir_make_node(idx);
        return true;
    }
    return false;
}

static bool vdir_ls(vfs_node_t *node) {
    const char *mypath = g_vdirs[node->internal_id].path;
    int mlen = strlen(mypath);

    for (int i = 0; i < VDIR_MAX; i++) {
        if (!g_vdirs[i].used) continue;
        const char *p = g_vdirs[i].path;
        if (strncmp(p, mypath, mlen) != 0) continue;
        if (p[mlen] != '/') continue;
        const char *rest = p + mlen + 1;
        if (strchr(rest, '/') != NULL) continue;

        vga_puts("      ");
        vga_puts(rest);
        vga_puts("\n");
        serial_puts("[ls] vdir entry=");
        serial_puts(rest);
        serial_puts("\n");
    }

    uint32_t n = vfs_mount_count();
    for (uint32_t i = 0; i < n; i++) {
        const mount_entry_t *me = vfs_mount_get(i);
        if (!me || !me->used) continue;
        const char *mp = me->mountpoint;
        if (strncmp(mp, mypath, mlen) != 0) continue;
        if (mp[mlen] != '/') continue;
        const char *rest = mp + mlen + 1;
        if (strchr(rest, '/') != NULL) continue;

        vga_puts("<DIR> ");
        vga_puts(rest);
        vga_puts("\n");
        serial_puts("[ls] mount entry=");
        serial_puts(rest);
        serial_puts("\n");
    }
    return true;
}

static bool vdir_readdir(vfs_node_t *node, uint32_t *cookie, struct dirent *out) {
    const char *mypath = g_vdirs[node->internal_id].path;
    int mlen = strlen(mypath);
    uint32_t idx = *cookie;

    /* Iterate vdir children first */
    for (int i = 0; i < VDIR_MAX; i++) {
        if (!g_vdirs[i].used) continue;
        const char *p = g_vdirs[i].path;
        if (strncmp(p, mypath, mlen) != 0) continue;
        if (p[mlen] != '/') continue;
        const char *rest = p + mlen + 1;
        if (strchr(rest, '/') != NULL) continue;
        if (idx == 0) {
            memset(out, 0, sizeof(*out));
            out->d_ino = (uint32_t)(i + 1);
            out->d_type = 0;
            uint32_t len = (uint32_t)strlen(rest);
            if (len > 255) len = 255;
            memcpy(out->d_name, rest, len);
            out->d_name[len] = '\0';
            out->d_reclen = (uint16_t)(sizeof(struct dirent) - 256 + len + 1);
            out->d_off = 1;
            *cookie = 1;
            return true;
        }
    }

    /* Then iterate mount points */
    uint32_t n = vfs_mount_count();
    uint32_t mount_base = 1;
    for (uint32_t i = 0; i < n; i++) {
        const mount_entry_t *me = vfs_mount_get(i);
        if (!me || !me->used) continue;
        const char *mp = me->mountpoint;
        if (strncmp(mp, mypath, mlen) != 0) continue;
        if (mp[mlen] != '/') continue;
        const char *rest = mp + mlen + 1;
        if (strchr(rest, '/') != NULL) continue;
        if (idx == mount_base) {
            memset(out, 0, sizeof(*out));
            out->d_ino = (uint32_t)(i + 1000);
            out->d_type = 0;
            uint32_t len = (uint32_t)strlen(rest);
            if (len > 255) len = 255;
            memcpy(out->d_name, rest, len);
            out->d_name[len] = '\0';
            out->d_reclen = (uint16_t)(sizeof(struct dirent) - 256 + len + 1);
            out->d_off = mount_base + 1;
            *cookie = mount_base + 1;
            return true;
        }
        mount_base++;
    }
    return false;
}

static vfs_filesystem_ops_t g_vdir_ops = {
    .lookup  = vdir_lookup,
    .read    = NULL,
    .ls      = vdir_ls,
    .readdir = vdir_readdir,
};

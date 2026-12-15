#ifndef FILEOPS_H
#define FILEOPS_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define PATH_CAP 128
#define IS_DIR(s) (((s).st_mode & 0170000) == 0040000)
#define IS_FILE(s) (((s).st_mode & 0170000) == 0100000)

static inline int write_all(int fd, const char *data, int len) {
    while (len > 0) {
        int n = write(fd, data, len);
        if (n <= 0) return -1;
        data += n;
        len -= n;
    }
    return 0;
}

static inline int complain(const char *tool, const char *path, const char *reason) {
    const char *parts[] = {tool, ": ", path, ": ", reason, "\n"};
    for (unsigned i = 0; i < sizeof(parts) / sizeof(*parts); i++)
        write_all(2, parts[i], strlen(parts[i]));
    return 1;
}

static inline int usage(const char *text) {
    write_all(2, "usage: ", 7);
    write_all(2, text, strlen(text));
    write_all(2, "\n", 1);
    return 2;
}

static inline const char *base_name(const char *path) {
    const char *base = path;
    for (; *path; path++) if (*path == '/' && path[1]) base = path + 1;
    return base;
}

static inline int copy_path(char *out, const char *path) {
    int n = strlen(path);
    if (!n || n >= PATH_CAP) return -1;
    if (n > 1 && path[n - 1] == '/') {
        struct stat st;
        if (sys_stat(path, &st) || !IS_DIR(st)) return -1;
        while (n > 1 && path[n - 1] == '/') n--;
    }
    memcpy(out, path, n);
    out[n] = 0;
    return 0;
}

static inline int append_name(char *path, const char *name) {
    int len = strlen(path), slash = len && path[len - 1] != '/';
    if (len + slash + strlen(name) >= PATH_CAP) return -1;
    if (slash) path[len++] = '/';
    strcpy(path + len, name);
    return 0;
}

static inline int same_node(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

/* Resolve the destination directory form shared by cp and mv. */
static inline int destination(char *out, const char *target, const char *src, int multiple) {
    struct stat info;
    if (copy_path(out, target)) return -1;
    if (!sys_stat(out, &info) && IS_DIR(info)) return append_name(out, base_name(src));
    return multiple || target[strlen(target) - 1] == '/' ? -1 : 0;
}

/* Keep the original name untouched until all bytes have reached the disk.
 * O_EXCL also protects temporary files left behind by an interrupted writer. */
static inline int start_replace(const char *path, char *tmp) {
    int prefix = base_name(path) - path;
    if (prefix + 9 >= PATH_CAP) return -1;
    memcpy(tmp, path, prefix);
    strcpy(tmp + prefix, ".ag000000");
    for (unsigned attempt = 0; attempt < 64; attempt++) {
        unsigned id = ((unsigned)getpid() << 6) + attempt;
        for (int i = 0; i < 6; i++, id >>= 4)
            tmp[prefix + 8 - i] = "0123456789abcdef"[id & 15];
        if (!strcmp(path, tmp)) continue;
        int fd = open(tmp, O_CREAT | O_EXCL | O_WRONLY);
        if (fd != -EEXIST) return fd;
    }
    return -1;
}

static inline int finish_replace(int fd, const char *tmp, const char *path, int failed) {
    if (close(fd) < 0) failed = 1;
    if (!failed && !sys_rename(tmp, path)) return 0;
    sys_unlink(tmp);
    return -1;
}

/* A single directory entry scratch buffer suffices. Copy the name into the
 * path before descending so recursion fits on the small user stack. */
typedef int (*visit_fn)(char *path, char *target);
static inline int visit_children(const char *tool, char *path, char *target, visit_fn visit) {
    static struct dirent entry;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return complain(tool, path, "cannot open directory");
    int len = strlen(path), dest_len = target ? strlen(target) : 0, failed = 0, n;
    while ((n = getdents(fd, &entry, sizeof(entry))) > 0) {
        const char *name = entry.d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        if (append_name(path, name) || (target && append_name(target, name)))
            failed = complain(tool, name, "path too long");
        else failed |= visit(path, target);
        path[len] = 0;
        if (target) target[dest_len] = 0;
    }
    close(fd);
    if (n < 0) failed = complain(tool, path, "cannot read directory");
    return failed;
}

#endif

#ifndef SH_PATH_H
#define SH_PATH_H

#include <string.h>
#include <syscall.h>

#define DEFAULT_PATH "/bin:/usr/bin:/sbin:/usr/sbin:/usr/local/bin:/usr/local/sbin"

static const char *next_directory(const char *path, char *dir, int size) {
    const char *end = strchr(path, ':');
    int length = end ? end - path : strlen(path);
    if (!length) strcpy(dir, ".");
    else if (length >= size) dir[0] = '\0';
    else { memcpy(dir, path, length); dir[length] = '\0'; }
    return end ? end + 1 : NULL;
}

static int regular_file(const char *path) {
    struct stat info;
    return !sys_stat(path, &info) && (info.st_mode & 0170000) == 0100000;
}

static const char *search_path(const char *name, const char *path) {
    static char full[256];
    if (!*name) return NULL;
    if (strchr(name, '/')) return regular_file(name) ? name : NULL;
    int n = strlen(name);
    while (path) {
        path = next_directory(path, full, sizeof(full));
        int length = strlen(full);
        if (!length || length + n + 6 > (int)sizeof(full)) continue;
        if (full[length - 1] != '/') full[length++] = '/';
        strcpy(full + length, name);
        if (regular_file(full)) return full;
        /* Also accept the historical .elf spelling and user-supplied .elf files. */
        if (n > 4 && !strcmp(name + n - 4, ".elf")) full[length + n - 4] = '\0';
        else strcpy(full + length + n, ".elf");
        if (regular_file(full)) return full;
    }
    return NULL;
}

#endif

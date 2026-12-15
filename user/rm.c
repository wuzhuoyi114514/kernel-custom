#include "fileops.h"

static int recursive, force, empty_dir;

static int remove_path(char *path, char *unused) {
    (void)unused;
    struct stat info;
    if (sys_stat(path, &info) < 0) return force ? 0 : complain("rm", path, "not found");
    if (IS_DIR(info)) {
        if (!recursive && !empty_dir) return complain("rm", path, "is a directory");
        if (recursive && visit_children("rm", path, NULL, remove_path)) return 1;
    }
    int r = IS_DIR(info) ? sys_rmdir(path) : sys_unlink(path);
    if (!r || (force && r == -ENOENT)) return 0;
    return complain("rm", path, r == -ENOTEMPTY ? "directory not empty" :
                    r == -EBUSY ? "in use" : "cannot remove");
}

/* Reject these before visiting children, including spellings such as /tmp/.. */
static int protected_path(const char *path) {
    const char *name = base_name(path);
    if (!strcmp(name, ".") || !strcmp(name, "..")) return 1;
    struct stat node, parent;
    if (sys_stat(path, &node) || !IS_DIR(node)) return 0;
    char cwd[PATH_CAP];
    if (!getcwd(cwd, sizeof(cwd))) return 1;
    for (;;) {
        if (sys_stat(cwd, &parent) || same_node(&node, &parent)) return 1;
        if (!cwd[1]) return node.st_dev != parent.st_dev;
        int len = strlen(cwd);
        while (len > 1 && cwd[--len] != '/') {}
        cwd[len ? len : 1] = 0;
    }
}

int main(int argc, char **argv) {
    int i = 1, failed = 0;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "--")) { i++; break; }
        for (char *p = argv[i] + 1; *p; p++) {
            if (*p == 'r' || *p == 'R') recursive = 1;
            else if (*p == 'f') force = 1;
            else if (*p == 'd') empty_dir = 1;
            else return usage("rm [-rdf] FILE...");
        }
    }
    if (i == argc && !force) return usage("rm [-rdf] FILE...");
    for (; i < argc; i++) {
        char path[PATH_CAP];
        if (copy_path(path, argv[i]) || protected_path(path))
            failed = complain("rm", argv[i], "refusing unsafe path");
        else failed |= remove_path(path, NULL);
    }
    return failed;
}

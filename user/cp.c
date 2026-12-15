#include "fileops.h"

static int recursive;
static char data[4096];

/* Walk the actual parent chain so ./, .. and relative aliases cannot turn
 * the destination into a child of the directory being copied. */
static int inside_source(const struct stat *src, const char *dest) {
    char parent[PATH_CAP], cwd[PATH_CAP];
    if (!getcwd(cwd, sizeof(cwd))) return 1;
    strcpy(parent, dest);
    char *base = (char *)base_name(parent);
    if (base == parent) strcpy(parent, ".");
    else *base = 0;
    if (chdir(parent)) return 1;
    int inside = 1;
    struct stat here;
    while (!sys_stat(".", &here) && !same_node(src, &here)) {
        if (!getcwd(parent, sizeof(parent))) break;
        if (!strcmp(parent, "/")) { inside = 0; break; }
        if (chdir("..")) break;
    }
    return chdir(cwd) || inside;
}

static int copy_item(char *src, char *dst) {
    struct stat in, out;
    if (sys_stat(src, &in)) return complain("cp", src, "not found");
    int exists = !sys_stat(dst, &out);
    if (exists && same_node(&in, &out)) return complain("cp", src, "same file");
    if (IS_DIR(in)) {
        if (!recursive) return complain("cp", src, "directory requires -r");
        if (inside_source(&in, dst)) return complain("cp", dst, "invalid destination directory");
        if (exists ? !IS_DIR(out) : sys_mkdir(dst) < 0)
            return complain("cp", dst, "cannot create directory");
        return visit_children("cp", src, dst, copy_item);
    }
    if (!IS_FILE(in) || (exists && !IS_FILE(out))) return complain("cp", src, "expected regular files");
    int reader = open(src, O_RDONLY);
    if (reader < 0) return complain("cp", src, "cannot open");
    char tmp[PATH_CAP];
    int writer = start_replace(dst, tmp);
    if (writer < 0) { close(reader); return complain("cp", dst, "cannot create file"); }
    int n;
    while ((n = read(reader, data, sizeof(data))) > 0)
        if (write_all(writer, data, n)) break;
    close(reader);
    if (finish_replace(writer, tmp, dst, n != 0)) return complain("cp", dst, "copy failed");
    return 0;
}

int main(int argc, char **argv) {
    int first = 1, failed = 0;
    if (first < argc && (!strcmp(argv[first], "-r") || !strcmp(argv[first], "-R"))) {
        recursive = 1;
        first++;
    }
    if (first < argc && !strcmp(argv[first], "--")) first++;
    else if (first < argc && argv[first][0] == '-') return usage("cp [-r] SOURCE... DEST");
    if (argc - first < 2) return usage("cp [-r] SOURCE... DEST");
    for (int i = first; i < argc - 1; i++) {
        char src[PATH_CAP], dst[PATH_CAP];
        if (copy_path(src, argv[i]) || destination(dst, argv[argc - 1], src, argc - first > 2))
            failed = complain("cp", argv[i], "invalid source or destination");
        else failed |= copy_item(src, dst);
    }
    return failed;
}

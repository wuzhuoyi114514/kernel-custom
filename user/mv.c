#include "fileops.h"

int main(int argc, char **argv) {
    int first = argc > 1 && !strcmp(argv[1], "--") ? 2 : 1;
    if (argc - first < 2) return usage("mv SOURCE... DEST");
    int failed = 0;
    for (int i = first; i < argc - 1; i++) {
        char src[PATH_CAP], dst[PATH_CAP];
        if (copy_path(src, argv[i]) || destination(dst, argv[argc - 1], src, argc - first > 2)) {
            failed = complain("mv", argv[i], "invalid source or destination");
            continue;
        }
        int r = sys_rename(src, dst);
        if (r < 0) failed = complain("mv", src,
            r == -EBUSY ? "in use" : r == -ENOENT ? "not found" :
            r == -EXDEV ? "different filesystems" : r == -ENOTEMPTY ? "destination not empty" :
            "cannot move to destination");
    }
    return failed;
}

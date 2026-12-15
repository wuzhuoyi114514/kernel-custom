#include "fileops.h"

int main(int argc, char **argv) {
    int create = 1, first = 1, failed = 0;
    if (first < argc && !strcmp(argv[first], "-c")) { create = 0; first++; }
    if (first < argc && !strcmp(argv[first], "--")) first++;
    else if (first < argc && argv[first][0] == '-') return usage("touch [-c] FILE...");
    if (first == argc) return usage("touch [-c] FILE...");
    for (int i = first; i < argc; i++) {
        int r = sys_touch(argv[i], create);
        if (r < 0 && (create || r != -ENOENT))
            failed = complain("touch", argv[i], "cannot update file");
    }
    return failed;
}

#include "fileops.h"

static int special(const char *pattern, char ch) { return *pattern == ch; }
#include "glob_match.h"

static const char *pattern;
static char type;

static int search(char *path, char *unused) {
    (void)unused;
    struct stat info;
    if (sys_stat(path, &info)) return complain("find", path, "not found");
    if ((!type || (type == 'd' && IS_DIR(info)) || (type == 'f' && IS_FILE(info))) &&
        (!pattern || glob_match(pattern, base_name(path))) && puts(path) == EOF)
        return complain("find", path, "write failed");
    return IS_DIR(info) ? visit_children("find", path, NULL, search) : 0;
}

int main(int argc, char **argv) {
    int args = 1, failed = 0;
    while (args < argc && argv[args][0] != '-') args++;
    for (int i = args; i < argc; i++) {
        if (!strcmp(argv[i], "-print")) continue;
        if (!strcmp(argv[i], "-name") && i + 1 < argc) pattern = argv[++i];
        else if (!strcmp(argv[i], "-type") && i + 1 < argc &&
                 (!strcmp(argv[i + 1], "f") || !strcmp(argv[i + 1], "d"))) type = argv[++i][0];
        else return usage("find [PATH...] [-name PATTERN] [-type f|d] [-print]");
    }
    char path[PATH_CAP] = ".";
    if (args == 1) return search(path, NULL);
    for (int i = 1; i < args; i++) {
        if (copy_path(path, argv[i])) failed = complain("find", argv[i], "invalid path");
        else failed |= search(path, NULL);
    }
    return failed;
}

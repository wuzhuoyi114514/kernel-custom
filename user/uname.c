#include "sysinfo_lib.h"

/* argv is supplied by the shared startup code. Values come from procfs. */
int main(int argc, char **argv, char **envp) {
    (void)envp;
    unsigned selected = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] != '-' || !argv[i][1]) goto usage;
        for (const char *p = argv[i] + 1; *p; p++) {
            if (*p == 's') selected |= 1;
            else if (*p == 'r') selected |= 2;
            else if (*p == 'm') selected |= 4;
            else if (*p == 'a') selected |= 7;
            else goto usage;
        }
    }
    if (!selected) selected = 1;
    char version[128];
    if (si_readfile("/proc/version", version, sizeof(version)) < 0) {
        si_put(2, "uname: cannot read /proc/version\n"); return 1;
    }
    char *fields[4];
    char *p = version;
    for (unsigned i = 0; i < 4; i++) {
        while (*p == ' ') p++;
        if (!*p || *p == '\n') goto invalid;
        fields[i] = p;
        while (*p && *p != ' ' && *p != '\n') p++;
        if (*p) *p++ = '\0';
    }
    const char *values[3] = { fields[0], fields[2], fields[3] };
    unsigned emitted = 0;
    for (unsigned i = 0; i < 3; i++) {
        if (!(selected & (1u << i))) continue;
        if (emitted++ && si_put(1, " ") < 0) return 1;
        if (si_put(1, values[i]) < 0) return 1;
    }
    return si_put(1, "\n") < 0;
invalid:
    si_put(2, "uname: invalid /proc/version\n"); return 1;
usage:
    si_put(2, "usage: uname [-s] [-r] [-m] [-a]\n"); return 1;
}

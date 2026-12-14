#include "sysinfo_lib.h"

void _start(void) {
    char value[48];
    int n = si_readfile("/proc/uptime", value, sizeof(value));
    if (n <= 0) { si_put(2, "uptime: cannot read /proc/uptime\n"); sys_exit(1); }
    if (value[n - 1] == '\n') value[--n] = '\0';
    int failed = si_put(1, "up ") < 0 || si_write(1, value, (unsigned)n) < 0 ||
                 si_put(1, " seconds\n") < 0;
    sys_exit(failed);
}

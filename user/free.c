#include "sysinfo_lib.h"

void _start(void) {
    char text[768];
    uint32_t total, available;
    if (si_readfile("/proc/meminfo", text, sizeof(text)) < 0 ||
        si_field(text, "MemTotal:", &total) < 0 ||
        si_field(text, "MemFree:", &available) < 0 || available > total) {
        si_put(2, "free: invalid /proc/meminfo\n"); sys_exit(1);
    }
    int failed = si_put(1, "Managed page pool (KiB):\n  total used free\n  ") < 0 ||
                 si_number(1, total) < 0 || si_put(1, " ") < 0 ||
                 si_number(1, total - available) < 0 || si_put(1, " ") < 0 ||
                 si_number(1, available) < 0 || si_put(1, "\n") < 0;
    const char *scope = si_find(text, "Scope:");
    if (scope && si_put(1, scope) < 0) failed = 1;
    sys_exit(failed);
}

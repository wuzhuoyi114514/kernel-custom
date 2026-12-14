#include "sysinfo_lib.h"

void _start(void) {
    sys_exit(si_copy("/proc/tasks"));
}

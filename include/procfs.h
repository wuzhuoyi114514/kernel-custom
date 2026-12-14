#ifndef PROCFS_H
#define PROCFS_H

#include <stdint.h>

void procfs_register(void);
/* Called by the PIT interrupt; rendering and input polling stay in process context. */
void procfs_tick(uint32_t elapsed_ms);
void procfs_uptime(uint32_t *seconds, uint32_t *nanoseconds);

#endif

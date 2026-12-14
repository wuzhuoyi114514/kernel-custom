#ifndef DMESG_H
#define DMESG_H

#include <stdint.h>

#define DMESG_BUF_SIZE 65536

void dmesg_init(void);
void dmesg_write(const char *msg);
uint32_t dmesg_read(char *buf, uint32_t size, uint32_t offset);
uint32_t dmesg_read_all(char *buf, uint32_t bufsize);
uint32_t dmesg_total(void);
extern int g_console_quiet;
void dmesg_set_console_quiet(int quiet);

#endif

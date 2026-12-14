#ifndef DEVFS_H
#define DEVFS_H

#include <stdint.h>
#include <stdbool.h>

#define DEVFS_MAX_DEVICES 16
#define DEVFS_NAME_MAX 31

typedef int (*devfs_read_fn)(uint32_t offset, uint32_t size, uint8_t *buf, void *priv);
typedef int (*devfs_write_fn)(uint32_t offset, uint32_t size, const uint8_t *buf, void *priv);

void devfs_register_device(const char *name, devfs_read_fn read,
                           devfs_write_fn write, void *priv, uint32_t size);
void devfs_register(void);

#endif

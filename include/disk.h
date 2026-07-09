#ifndef DISK_H
#define DISK_H

#include <stdint.h>

bool disk_read(uint32_t lba, uint8_t *buffer, uint32_t sector_count);
bool disk_read_ex(uint32_t drive, uint32_t lba, uint8_t *buffer, uint32_t sector_count);

#endif

#ifndef _DIRENT_H
#define _DIRENT_H

#include <stdint.h>

struct dirent {
    uint32_t  d_ino;
    uint32_t  d_off;
    uint16_t  d_reclen;
    uint8_t   d_type;
    char      d_name[256];
};

#endif


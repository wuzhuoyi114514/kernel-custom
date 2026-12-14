#ifndef _TIME_H
#define _TIME_H

#include <stdint.h>
#include <syscall.h>

struct timespec {
    uint32_t tv_sec;
    uint32_t tv_nsec;
};

struct timeval {
    uint32_t tv_sec;
    uint32_t tv_usec;
};

#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1

static inline int clock_gettime(int clk_id, struct timespec *tp) {
    return sys_clock_gettime(clk_id, tp);
}

static inline int nanosleep(const struct timespec *req, struct timespec *rem) {
    return sys_nanosleep(req, rem);
}

#endif

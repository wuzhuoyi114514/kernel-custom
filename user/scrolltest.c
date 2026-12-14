/* Console throughput and pixel-regression workload. No terminal escape
 * sequences: this exercises the same scrolling path as ordinary shell tools. */
#include "sysinfo_lib.h"

#define SCROLL_LINES 2048u
#define BATCH_LINES 64u
static char batch[4096];

static int uptime_centiseconds(uint32_t *value) {
    char text[48];
    if (si_readfile("/proc/uptime", text, sizeof(text)) < 0) return -1;
    const char *p = text;
    uint32_t seconds = 0;
    if (*p < '0' || *p > '9') return -1;
    do {
        unsigned digit = (unsigned)(*p++ - '0');
        if (seconds > (0xFFFFFFFFu / 100u - digit) / 10u) return -1;
        seconds = seconds * 10u + digit;
    } while (*p >= '0' && *p <= '9');
    if (*p++ != '.' || p[0] < '0' || p[0] > '9' ||
        p[1] < '0' || p[1] > '9' || p[2] != '\n' || p[3]) return -1;
    uint32_t fraction = (uint32_t)(p[0] - '0') * 10u + (uint32_t)(p[1] - '0');
    if (seconds > (0xFFFFFFFFu - fraction) / 100u) return -1;
    *value = seconds * 100u + fraction;
    return 0;
}

static unsigned append(char *destination, unsigned at, const char *text) {
    while (*text) destination[at++] = *text++;
    return at;
}

void _start(void) {
    uint32_t before = 0, after = 0;
    if (uptime_centiseconds(&before) < 0) {
        si_put(2, "SCROLL ERROR uptime\n"); sys_exit(1);
    }
    sys_clear();
    if (si_put(1, "SCROLL BEGIN lines=2048 batch=64\n") < 0) sys_exit(1);
    for (unsigned first = 0; first < SCROLL_LINES; first += BATCH_LINES) {
        unsigned length = 0;
        for (unsigned line = first; line < first + BATCH_LINES; line++) {
            length = append(batch, length, "SCROLL ROW ");
            batch[length++] = '0' + line / 1000u;
            batch[length++] = '0' + line / 100u % 10u;
            batch[length++] = '0' + line / 10u % 10u;
            batch[length++] = '0' + line % 10u;
            length = append(batch, length, " abcdefghijklmnopqrstuvwxyz 0123456789\n");
        }
        if (si_write(1, batch, length) < 0) {
            si_put(2, "SCROLL ERROR write\n"); sys_exit(1);
        }
    }
    if (uptime_centiseconds(&after) < 0 || after < before) {
        si_put(2, "SCROLL ERROR uptime\n"); sys_exit(1);
    }
    /* This is observed PIT time. A syscall that masks interrupts can lose
     * timer ticks, so the host regression also records wall-clock elapsed. */
    if (si_put(1, "SCROLL TIME centiseconds=") < 0 ||
        si_number(1, after - before) < 0 ||
        si_put(1, "\nSCROLL TAIL ONE\nSCROLL TAIL TWO\nSCROLL DONE\n") < 0)
        sys_exit(1);
    sys_exit(0);
}

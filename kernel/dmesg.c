#include "../include/dmesg.h"
#include "../include/string.h"

static char  ring[DMESG_BUF_SIZE];
static uint32_t head = 0;
static uint32_t total = 0;
static int g_ready = 0;

int g_console_quiet = 0;

void dmesg_set_console_quiet(int quiet) {
    g_console_quiet = quiet;
}

int dmesg_is_ready(void) {
    return g_ready;
}

void dmesg_init(void) {
    head = 0;
    total = 0;
    g_console_quiet = 0;
    g_ready = 1;
    memset(ring, 0, DMESG_BUF_SIZE);
}

void dmesg_write(const char *msg) {
    if (!msg) return;
    while (*msg) {
        ring[head] = *msg++;
        head = (head + 1) % DMESG_BUF_SIZE;
        if (total < DMESG_BUF_SIZE) total++;
        else total = DMESG_BUF_SIZE;
    }
}

uint32_t dmesg_read(char *buf, uint32_t size, uint32_t offset) {
    if (offset >= total) return 0;
    uint32_t avail = total - offset;
    if (size > avail) size = avail;

    uint32_t start = (head + DMESG_BUF_SIZE - total + offset) % DMESG_BUF_SIZE;
    for (uint32_t i = 0; i < size; i++) {
        buf[i] = ring[(start + i) % DMESG_BUF_SIZE];
    }
    return size;
}

uint32_t dmesg_read_all(char *buf, uint32_t bufsize) {
    if (total == 0) return 0;
    uint32_t toread = total;
    if (toread > bufsize) toread = bufsize;

    uint32_t start = (head + DMESG_BUF_SIZE - total) % DMESG_BUF_SIZE;
    for (uint32_t i = 0; i < toread; i++) {
        buf[i] = ring[(start + i) % DMESG_BUF_SIZE];
    }
    return toread;
}

uint32_t dmesg_total(void) {
    return total;
}

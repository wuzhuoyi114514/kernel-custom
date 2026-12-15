#ifndef AKAOS_INITQUEUE_H
#define AKAOS_INITQUEUE_H
#include <initctl.h>
#include <errno.h>
/* Included once per kernel. Kernel scheduling locks protect the queue. */
static int init_registered;
static struct init_request init_requests[8];
static unsigned init_read, init_count;
static int init_post(const struct init_request *request) {
    if (!init_registered) return -ENODEV;
    if (request->action < INIT_RELOAD || request->action > INIT_REBOOT ||
        request->name[31]) return -EINVAL;
    if (init_count == 8) return -EAGAIN;
    init_requests[(init_read + init_count++) % 8] = *request;
    return 0;
}
static int init_take(struct init_request *request) {
    if (!init_count) return 0;
    *request = init_requests[init_read];
    init_read = (init_read + 1) % 8; init_count--;
    return 1;
}
#endif

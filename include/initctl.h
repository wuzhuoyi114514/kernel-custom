#ifndef AKAOS_INITCTL_H
#define AKAOS_INITCTL_H
/* Native ABI shared by both kernels. Requests are copied into a bounded FIFO. */
#define SYS_INITCTL 68u
#define INIT_REGISTER 0
#define INIT_WAIT 1
#define INIT_POST 2
#define INIT_TREE 3
#define INIT_BROADCAST 4
#define INIT_RELOAD 1
#define INIT_RESTART 2
#define INIT_START 3
#define INIT_STOP 4
#define INIT_POWEROFF 5
#define INIT_REBOOT 6
struct init_request { unsigned action; char name[32]; };
static inline int sys_initctl(unsigned op, void *data, unsigned value) {
    int result;
    __asm__ volatile("int $0x80" : "=a"(result)
                     : "a"(SYS_INITCTL), "b"(op), "c"(data), "d"(value) : "memory");
    return result;
}
#endif

#include "../include/syscall.h"

#define BUF_SIZE 4096

int main(void) {
    int fd = sys_open("/dev/kmsg", 0);
    if (fd < 0) {
        sys_write(2, "Cannot open /dev/kmsg\n", 22);
        sys_exit(1);
    }
    char buf[BUF_SIZE];
    for (;;) {
        int n = sys_read(fd, buf, BUF_SIZE);
        if (n <= 0) break;
        sys_write(1, buf, n);
    }
    sys_close(fd);
    sys_exit(0);
    return 0;
}

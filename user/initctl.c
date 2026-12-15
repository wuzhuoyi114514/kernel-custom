#include <initctl.h>
#include <syscall.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
int main(int argc, char **argv, char **envp) {
    (void)envp;
    if (argc == 2 && !strcmp(argv[1], "status")) {
        int fd = sys_open("/run/init.status", O_RDONLY);
        if (fd < 0) { printf("initctl: status unavailable\n"); return 1; }
        char buf[256]; int n;
        while ((n = sys_read(fd, buf, sizeof buf)) > 0) sys_write(1, buf, n);
        sys_close(fd); return n < 0;
    }
    struct init_request req = {0};
    if (argc == 2 && !strcmp(argv[1], "reload")) req.action = INIT_RELOAD;
    if (argc == 2 && !strcmp(argv[1], "poweroff")) req.action = INIT_POWEROFF;
    if (argc == 2 && !strcmp(argv[1], "reboot")) req.action = INIT_REBOOT;
    if (argc == 3 && (unsigned)strlen(argv[2]) < sizeof req.name) {
        if (!strcmp(argv[1], "restart")) req.action = INIT_RESTART;
        if (!strcmp(argv[1], "start")) req.action = INIT_START;
        if (!strcmp(argv[1], "stop")) req.action = INIT_STOP;
        strcpy(req.name, argv[2]);
    }
    if (!req.action) {
        printf("usage: initctl status|reload|poweroff|reboot|start ID|stop ID|restart ID\n");
        return 1;
    }
    int result = sys_initctl(INIT_POST, &req, 0);
    if (result < 0) printf("initctl: request failed (%d)\n", result);
    return result < 0;
}

/* Guest regression helper for PID 1 adoption of live and zombie grandchildren. */
#include <stdio.h>
#include <fcntl.h>
#include <time.h>
#include <sys/wait.h>
#include <initctl.h>
#include <string.h>
static unsigned millis(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec*1000 + t.tv_nsec/1000000;
}
static void delay(unsigned ms) {
#ifdef __x86_64__
    struct timespec request = {ms/1000, (ms%1000)*1000000};
    sys_nanosleep(&request, NULL);
#else
    unsigned start = millis();
    while (millis()-start < ms) sys_yield();
#endif
}
static void record(const char *path, int value) {
    int fd = sys_open(path, O_CREAT|O_TRUNC|O_WRONLY);
    if (fd < 0 || sys_write(fd, &value, sizeof value) != sizeof value) sys_exit(10);
    sys_close(fd);
}
int main(int argc, char **argv, char **envp) {
    (void)envp;
    if (argc == 2 && !strcmp(argv[1], "service")) {
        int pid = sys_fork();
        if (pid < 0) return 20;
        if (!pid) {
            record("/tmp/init-service-child", sys_getpid());
            for (;;) delay(1000);
        }
        delay(200);
        return 0;
    }
    if (sys_kill(1, 9) >= 0 || sys_initctl(INIT_REGISTER, NULL, 0) >= 0) return 21;
    int mid = sys_fork();
    if (mid < 0) return 1;
    if (!mid) {
        int child = sys_fork();
        if (child < 0) sys_exit(2);
        if (!child) {
            unsigned limit = millis()+3000;
            while (sys_getppid()!=1 && millis()<limit) sys_yield();
            record("/tmp/init-orphan", sys_getppid());
            sys_exit(0);
        }
        record("/tmp/init-live-pid", child);
        sys_exit(0);
    }
    int status;
    if (sys_waitpid(mid, &status, 0)!=mid || status) return 3;
    delay(500);
    int fd=sys_open("/tmp/init-orphan", O_RDONLY), parent=0;
    if (fd<0 || sys_read(fd,&parent,sizeof parent)!=sizeof parent || parent!=1) return 4;
    sys_close(fd);
    mid=sys_fork();
    if (mid<0) return 5;
    if (!mid) {
        int child=sys_fork();
        if (child<0) sys_exit(6);
        if (!child) sys_exit(0);
        record("/tmp/init-zombie-pid",child);
        delay(400); /* Grandchild becomes a zombie before its parent exits. */
        sys_exit(0);
    }
    if (sys_waitpid(mid,&status,0)!=mid || status) return 7;
    delay(500);
    puts("initprobe live and zombie orphan adoption PASS");
    return 0;
}

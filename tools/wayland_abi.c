#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <linux/input-event-codes.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include "../include/aka_wm.h"
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#define CHECK(x) do {if (!(x)) {fprintf(stderr,"wayland ABI FAIL line %d (%s), errno=%d\n",__LINE__,#x,errno);exit(1);}} while (0)
static void send_fd(int socket, int file, const char *bytes) {
    char control[CMSG_SPACE(sizeof(int))]={0};
    struct iovec vec[2]={{(void *)bytes,1},{(void *)(bytes+1),1}};
    struct msghdr msg={.msg_iov=vec,.msg_iovlen=2,.msg_control=control,.msg_controllen=sizeof control};
    struct cmsghdr *c=CMSG_FIRSTHDR(&msg);
    c->cmsg_level=SOL_SOCKET;c->cmsg_type=SCM_RIGHTS;c->cmsg_len=CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c),&file,sizeof file);
    CHECK(sendmsg(socket,&msg,MSG_NOSIGNAL)==2);
}
static void exercise(void) {
    int pair[2];CHECK(!socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0,pair));
    struct pollfd pollfd={.fd=pair[1],.events=POLLIN};
    CHECK(poll(&pollfd,1,0)==0);
    int ep=epoll_create1(EPOLL_CLOEXEC);CHECK(ep>=0);
    struct epoll_event ev={.events=EPOLLIN|EPOLLET,.data.u64=73};
    CHECK(!epoll_ctl(ep,EPOLL_CTL_ADD,pair[1],&ev));
    CHECK(epoll_wait(ep,&ev,1,0)==0);
    int file=memfd_create("Wayland ABI",MFD_CLOEXEC|MFD_ALLOW_SEALING);CHECK(file>=0);
    CHECK(!ftruncate(file,8192));
    uint8_t *map=mmap(NULL,8192,PROT_READ|PROT_WRITE,MAP_SHARED,file,0);CHECK(map!=MAP_FAILED);
    map[4096]=42;
    CHECK(!mprotect(map,8192,PROT_READ) && !mprotect(map,8192,PROT_READ|PROT_WRITE));
    int child=fork();CHECK(child>=0);
    if (!child) {map[4096]=91;_exit(0);}
    int status;CHECK(waitpid(child,&status,0)==child && status==0 && map[4096]==91);
    CHECK(!fcntl(file,F_ADD_SEALS,F_SEAL_SHRINK));
    CHECK(ftruncate(file,4096)==-1 && errno==EPERM);
    CHECK(!posix_fallocate(file,0,12288));
    struct stat st;CHECK(!fstat(file,&st) && st.st_size==12288 && S_ISREG(st.st_mode));
    send_fd(pair[0],file,"ab");CHECK(!close(file));
    CHECK(epoll_wait(ep,&ev,1,0)==1 && ev.data.u64==73);
    CHECK(epoll_wait(ep,&ev,1,0)==0);
    char bytes[8]={0}, control[CMSG_SPACE(sizeof(int))]={0};
    struct iovec vec={bytes,sizeof bytes};
    struct msghdr msg={.msg_iov=&vec,.msg_iovlen=1,.msg_control=control,.msg_controllen=sizeof control};
    CHECK(recvmsg(pair[1],&msg,MSG_CMSG_CLOEXEC)==2 && !memcmp(bytes,"ab",2));
    struct cmsghdr *c=CMSG_FIRSTHDR(&msg);CHECK(c && c->cmsg_level==SOL_SOCKET && c->cmsg_type==SCM_RIGHTS);
    int received;memcpy(&received,CMSG_DATA(c),sizeof received);
    CHECK(fcntl(received,F_GETFD)==FD_CLOEXEC);
    uint8_t *alias=mmap(NULL,8192,PROT_READ,MAP_PRIVATE,received,0);CHECK(alias!=MAP_FAILED && alias[4096]==91);
    CHECK(!munmap(alias,8192));
    send_fd(pair[0],received,"cd");
    msg.msg_control=NULL;msg.msg_controllen=0;
    CHECK(recvmsg(pair[1],&msg,0)==2 && (msg.msg_flags&MSG_CTRUNC));
    send_fd(pair[0],received,"ef");
    CHECK(read(pair[1],bytes,1)==1 && bytes[0]=='e');
    msg.msg_control=control;msg.msg_controllen=sizeof control;
    CHECK(recvmsg(pair[1],&msg,0)==1 && bytes[0]=='f' && !msg.msg_controllen);
    struct ucred cred;socklen_t len=sizeof cred;
    CHECK(!getsockopt(pair[0],SOL_SOCKET,SO_PEERCRED,&cred,&len) && cred.uid==getuid());
    CHECK(!close(received) && !munmap(map,8192));
    CHECK(!close(pair[0]));pollfd.events=POLLIN;
    CHECK(poll(&pollfd,1,0)==1 && (pollfd.revents&POLLHUP));
    CHECK(recvmsg(pair[1],&msg,0)==0);
    CHECK(!close(pair[1]) && !close(ep));
}
static void sealed_keymap(void) {
    int file = memfd_create("keymap", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    const char keymap[] = "keymap";
    CHECK(file >= 0 && pwrite(file, keymap, sizeof keymap, 0) == sizeof keymap);
    void *map = mmap(NULL, sizeof keymap, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
    CHECK(map != MAP_FAILED);
    int seals = F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;
    CHECK(fcntl(file, F_ADD_SEALS, seals) == -1 && errno == EBUSY);
    CHECK(!munmap(map, sizeof keymap));
    CHECK(!fcntl(file, F_ADD_SEALS, seals) && fcntl(file, F_GET_SEALS) == seals);
    CHECK(write(file, "x", 1) == -1 && errno == EPERM);
    CHECK(pwrite(file, "x", 1, 0) == -1 && errno == EPERM);
    CHECK(ftruncate(file, sizeof keymap + 1) == -1 && errno == EPERM);
    CHECK(ftruncate(file, 0) == -1 && errno == EPERM);
    CHECK(mmap(NULL, sizeof keymap, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0) == MAP_FAILED && errno == EPERM);
    map = mmap(NULL, sizeof keymap, PROT_READ, MAP_SHARED, file, 0);
    CHECK(map != MAP_FAILED && !memcmp(map, keymap, sizeof keymap));
    CHECK(mprotect(map, sizeof keymap, PROT_READ | PROT_WRITE) == -1 && errno == EACCES);
    CHECK(!munmap(map, sizeof keymap));
    char *copy = mmap(NULL, sizeof keymap, PROT_READ | PROT_WRITE, MAP_PRIVATE, file, 0);
    CHECK(copy != MAP_FAILED);
    copy[0] = 'x';
    char bytes[sizeof keymap];
    CHECK(pread(file, bytes, sizeof bytes, 0) == sizeof bytes && !memcmp(bytes, keymap, sizeof bytes));
    CHECK(!munmap(copy, sizeof keymap));
    int duplicate = fcntl(file, F_DUPFD_CLOEXEC, 0);
    CHECK(duplicate >= 0 && fcntl(duplicate, F_GETFD) == FD_CLOEXEC);
    CHECK(!close(file));
    int pair[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair));
    int child = fork();
    CHECK(child >= 0);
    if (!child) {
        CHECK(!close(pair[0]) && !close(duplicate));
        char tag[2], control[CMSG_SPACE(sizeof(int))] = {0};
        struct iovec vec = {tag, sizeof tag};
        struct msghdr msg = {.msg_iov = &vec, .msg_iovlen = 1,
                             .msg_control = control, .msg_controllen = sizeof control};
        CHECK(recvmsg(pair[1], &msg, MSG_CMSG_CLOEXEC) == 2 && !memcmp(tag, "km", 2));
        struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
        CHECK(c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS &&
              c->cmsg_len == CMSG_LEN(sizeof(int)) && !(msg.msg_flags & MSG_CTRUNC));
        int received;
        memcpy(&received, CMSG_DATA(c), sizeof received);
        CHECK(fcntl(received, F_GETFD) == FD_CLOEXEC && fcntl(received, F_GET_SEALS) == seals);
        map = mmap(NULL, sizeof keymap, PROT_READ, MAP_SHARED, received, 0);
        CHECK(map != MAP_FAILED && !memcmp(map, keymap, sizeof keymap));
        _exit(0);
    }
    CHECK(!close(pair[1]));
    send_fd(pair[0], duplicate, "km");
    CHECK(!close(duplicate) && !close(pair[0]));
    int status;
    CHECK(waitpid(child, &status, 0) == child && status == 0);
}
static void receive_timeout(void) {
    int pair[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    struct timeval timeout = {.tv_usec = 50000};
    CHECK(!setsockopt(pair[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout));
    struct timespec before, after;
    CHECK(!clock_gettime(CLOCK_MONOTONIC, &before));
    char byte;
    CHECK(read(pair[0], &byte, 1) == -1 && errno == EAGAIN);
    CHECK(!clock_gettime(CLOCK_MONOTONIC, &after));
    CHECK((after.tv_sec - before.tv_sec) * 1000000000LL + after.tv_nsec - before.tv_nsec >= 40000000);
    CHECK(write(pair[1], "x", 1) == 1 && read(pair[0], &byte, 1) == 1 && byte == 'x');
    CHECK(!close(pair[0]) && !close(pair[1]));
}
static void console_output(void) {
    int first = open("/dev/tty", O_RDWR | O_CLOEXEC);
    int second = open("/dev/tty", O_RDWR | O_CLOEXEC | O_NONBLOCK);
    struct aka_wm_mode mode;
    CHECK(first >= 0 && second >= 0);
    CHECK(ioctl(first, AKA_WM_ACQUIRE, &mode) == 0 && mode.width && mode.height);
    CHECK(ioctl(second, AKA_WM_ACQUIRE, &mode) == -1 && errno == EBUSY);
    CHECK(ioctl(second, AKA_WM_PRESENT, NULL) == -1 && errno == EPERM);
    CHECK(ioctl(first, AKA_WM_PRESENT, NULL) == -1 && errno == EFAULT);
    struct aka_input_frame frame;
    CHECK(ioctl(second, AKA_WM_INPUT, &frame) == -1 && errno == EPERM);
    CHECK(ioctl(first, AKA_WM_INPUT, NULL) == -1 && errno == EFAULT);
    char byte;
    CHECK(read(second, &byte, 1) == -1 && errno == EAGAIN);
    int copy = dup(first);
    CHECK(copy >= 0 && close(first) == 0);
    CHECK(ioctl(second, AKA_WM_ACQUIRE, &mode) == -1 && errno == EBUSY);
    CHECK(close(copy) == 0 && ioctl(second, AKA_WM_ACQUIRE, &mode) == 0);
    CHECK(ioctl(second, AKA_WM_INPUT, &frame) == -1 && errno == EAGAIN);
    CHECK(close(second) == 0);
    int child = fork(), status;
    CHECK(child >= 0);
    if (!child) {
        int owner = open("/dev/tty", O_RDWR | O_CLOEXEC);
        CHECK(owner >= 0 && !ioctl(owner, AKA_WM_ACQUIRE, &mode));
        kill(getpid(), SIGSEGV);
        _exit(1);
    }
    CHECK(waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
    int next = open("/dev/tty", O_RDWR | O_CLOEXEC);
    CHECK(next >= 0 && !ioctl(next, AKA_WM_ACQUIRE, &mode) && !close(next));
    puts("console output ABI PASS");
}
/* QMP drives the real USB keyboard and mouse while this owns the console. */
static void raw_input(void) {
    struct aka_wm_mode mode;
    int fd = open("/dev/tty", O_RDWR | O_CLOEXEC);
    CHECK(fd >= 0 && !ioctl(fd, AKA_WM_ACQUIRE, &mode));
    setvbuf(stdout, NULL, _IOLBF, 0);
    puts("raw input ready");
    for (;;) {
        struct aka_input_frame frame;
        CHECK(!ioctl(fd, AKA_WM_INPUT, &frame));
        CHECK(frame.count >= 2 && frame.count <= 12);
        struct aka_input_event syn = frame.events[frame.count - 1];
        CHECK(syn.type == EV_SYN && syn.code == SYN_REPORT && !syn.value);
        for (unsigned i = 0; i + 1 < frame.count; i++) {
            struct aka_input_event e = frame.events[i];
            CHECK(e.type == EV_KEY || e.type == EV_REL);
            printf("%s %u %d\n", e.type == EV_KEY ? "EV_KEY" : "EV_REL", e.code, e.value);
            if (e.type == EV_KEY && e.code == KEY_ESC && !e.value) {
                CHECK(!close(fd));
                puts("raw input PASS");
                return;
            }
        }
    }
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--input")) {
        raw_input();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--console")) {
        console_output();
        return 0;
    }
    sealed_keymap();
    receive_timeout();
    for (unsigned i=0;i<6;i++) exercise();
    int pair[2];CHECK(!socketpair(AF_UNIX,SOCK_STREAM,0,pair));
    int child=fork();CHECK(child>=0);
    if (!child) {close(pair[0]);usleep(30000);CHECK(write(pair[1],"x",1)==1);close(pair[1]);_exit(0);}
    close(pair[1]);char byte;CHECK(read(pair[0],&byte,1)==1 && byte=='x');
    int status;CHECK(waitpid(child,&status,0)==child && !status);close(pair[0]);
    puts("wayland ABI PASS rights, CLOEXEC, polling, shared memory, fork and disconnect");return 0;
}

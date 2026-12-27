#ifndef _SYS_SOCKET_H
#define _SYS_SOCKET_H

#include <stdint.h>

#define AF_UNIX   1
#define AF_INET   2
#define AF_INET6 10

#define SOCK_STREAM 1
#define SOCK_DGRAM  2
#define SOCK_RAW    3
#define SOCK_NONBLOCK 0x800
#define SOCK_CLOEXEC 0x80000

#define SOL_SOCKET  1

#define SO_REUSEADDR 2
#define SO_TYPE 3
#define SO_ERROR 4
#define SO_RCVTIMEO 20
#define SO_SNDTIMEO 21

#define MSG_NONE 0
#define MSG_PEEK 2
#define MSG_TRUNC 0x20
#define MSG_DONTWAIT 0x40
#define MSG_NOSIGNAL 0x4000

typedef uint32_t socklen_t;

/* Keep the same argument vectors as Linux i386 socketcall. */
enum {
    SC_SOCKET = 1, SC_BIND, SC_CONNECT, SC_LISTEN, SC_ACCEPT,
    SC_GETSOCKNAME, SC_GETPEERNAME, SC_SEND = 9, SC_RECV, SC_SENDTO,
    SC_RECVFROM, SC_SHUTDOWN, SC_SETSOCKOPT, SC_GETSOCKOPT, SC_ACCEPT4 = 18
};

#define SHUT_RD   0
#define SHUT_WR   1
#define SHUT_RDWR 2

struct sockaddr {
    uint16_t sa_family;
    char     sa_data[14];
};

struct sockaddr_un {
    uint16_t sun_family;
    char     sun_path[108];
};

#ifndef __KERNEL__
#include <syscall.h>

static inline int socket(int domain, int type, int protocol) {
    return sys_socket(domain, type, protocol);
}

static inline int bind(int sockfd, const struct sockaddr *addr, uint32_t addrlen) {
    return sys_bind(sockfd, addr, addrlen);
}

static inline int connect(int sockfd, const struct sockaddr *addr, uint32_t addrlen) {
    return sys_connect(sockfd, addr, addrlen);
}

static inline int listen(int sockfd, int backlog) {
    return sys_listen(sockfd, backlog);
}

static inline int accept(int sockfd, struct sockaddr *addr, uint32_t *addrlen) {
    return sys_accept(sockfd, addr, addrlen);
}

static inline int sendto(int fd, const void *buf, unsigned n, int flags,
                         const struct sockaddr *addr, socklen_t len) {
    return sys_socketcall(SC_SENDTO, (uintptr_t[]){fd, (uintptr_t)buf, n, flags, (uintptr_t)addr, len});
}

static inline int recvfrom(int fd, void *buf, unsigned n, int flags,
                           struct sockaddr *addr, socklen_t *len) {
    return sys_socketcall(SC_RECVFROM, (uintptr_t[]){fd, (uintptr_t)buf, n, flags, (uintptr_t)addr, (uintptr_t)len});
}

static inline int send(int fd, const void *buf, unsigned n, int flags) {
    return sendto(fd, buf, n, flags, 0, 0);
}

static inline int recv(int fd, void *buf, unsigned n, int flags) {
    return recvfrom(fd, buf, n, flags, 0, 0);
}

static inline int getsockname(int fd, struct sockaddr *addr, socklen_t *len) {
    return sys_socketcall(SC_GETSOCKNAME, (uintptr_t[]){fd, (uintptr_t)addr, (uintptr_t)len});
}

static inline int getpeername(int fd, struct sockaddr *addr, socklen_t *len) {
    return sys_socketcall(SC_GETPEERNAME, (uintptr_t[]){fd, (uintptr_t)addr, (uintptr_t)len});
}

static inline int setsockopt(int fd, int level, int name, const void *value, socklen_t len) {
    return sys_socketcall(SC_SETSOCKOPT, (uintptr_t[]){fd, level, name, (uintptr_t)value, len});
}

static inline int getsockopt(int fd, int level, int name, void *value, socklen_t *len) {
    return sys_socketcall(SC_GETSOCKOPT, (uintptr_t[]){fd, level, name, (uintptr_t)value, (uintptr_t)len});
}

static inline int shutdown(int fd, int how) {
    return sys_socketcall(SC_SHUTDOWN, (uintptr_t[]){fd, how});
}
#endif

#endif

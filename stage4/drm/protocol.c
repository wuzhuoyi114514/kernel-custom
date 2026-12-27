#define _GNU_SOURCE
#include "protocol.h"
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int drm_send(int socket, struct drm_message *msg, int fd) {
    struct iovec iov = {msg, sizeof(*msg)};
    struct msghdr m = {.msg_iov = &iov, .msg_iovlen = 1};
    char control[CMSG_SPACE(sizeof(fd))] = {0};
    if (fd >= 0) {
        m.msg_control = control;
        m.msg_controllen = sizeof(control);
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(fd));
        memcpy(CMSG_DATA(c), &fd, sizeof(fd));
    }
    while (iov.iov_len) {
        ssize_t n = sendmsg(socket, &m, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        m.msg_controllen = 0;
        iov.iov_base = (char *)iov.iov_base + n;
        iov.iov_len -= n;
    }
    return 0;
}
int drm_receive(int socket, struct drm_message *msg, int *fd) {
    size_t done = 0;
    if (fd) *fd = -1;
    while (done < sizeof(*msg)) {
        struct iovec iov = {(char *)msg + done, sizeof(*msg) - done};
        struct msghdr m = {.msg_iov = &iov, .msg_iovlen = 1};
        char control[CMSG_SPACE(sizeof(int))] = {0};
        if (fd && !done) {
            m.msg_control = control;
            m.msg_controllen = CMSG_LEN(sizeof(int));
        }
        ssize_t n = recvmsg(socket, &m, MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (fd && *fd >= 0) close(*fd);
            return n == 0 && !done ? 0 : -1;
        }
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        if (fd && c && c->cmsg_type == SCM_RIGHTS && c->cmsg_level == SOL_SOCKET &&
            c->cmsg_len == CMSG_LEN(sizeof(int))) memcpy(fd, CMSG_DATA(c), sizeof(int));
        if (m.msg_flags & MSG_CTRUNC) {
            if (fd && *fd >= 0) close(*fd);
            return -1;
        }
        done += n;
    }
    return 1;
}

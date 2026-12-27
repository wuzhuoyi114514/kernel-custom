#define _GNU_SOURCE
#include "../userdb.h"
#include "linux.h"
#include "protocol.h"
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/resource.h>
#include <sys/prctl.h>
#include <sys/wait.h>

struct drm_file {
    uint32_t next_id, handle, fb_id;
    size_t size;
    int fd;
    void *pixels;
};
static void release_buffer(struct drm_file *file) {
    if (!file->handle) return;
    munmap(file->pixels, file->size);
    close(file->fd);
    file->handle = file->fb_id = 0;
}
static int drm_gem_dumb_create(struct drm_device *dev, struct drm_file *file,
                               struct drm_mode_create_dumb *args) {
    if (args->width != dev->width || args->height != dev->height || args->bpp != 32 ||
        args->flags) return -EINVAL;
    if (file->handle) return -EBUSY;
    if (file->next_id == UINT32_MAX) return -EOVERFLOW;
    size_t size = (size_t)dev->width * dev->height * 4;
    int fd = memfd_create("drm-dumb", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) return -errno;
    if (ftruncate(fd, size) ||
        fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL)) goto fail;
    void *pixels = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) goto fail;
    file->fd = fd;
    file->size = args->size = size;
    file->pixels = pixels;
    file->handle = args->handle = ++file->next_id;
    args->pitch = dev->width * 4;
    return 0;
fail: {
    int err = errno;
    close(fd);
    return -err;
}
}
static int drm_ioctl(struct drm_device *dev, struct drm_file *file, struct drm_message *msg,
                     int *reply_fd) {
    switch (msg->cmd) {
    case AKA_DRM_MODE:
        msg->mode.width = dev->width;
        msg->mode.height = dev->height;
        return 0;
    case DRM_IOCTL_GET_CAP:
        if (msg->cap.capability != DRM_CAP_DUMB_BUFFER) return -EINVAL;
        msg->cap.value = 1;
        return 0;
    case DRM_IOCTL_MODE_CREATE_DUMB:
        return drm_gem_dumb_create(dev, file, &msg->create);
    case DRM_IOCTL_MODE_MAP_DUMB:
        if (!file->handle || msg->map.handle != file->handle) return -ENOENT;
        msg->map.offset = 0;
        *reply_fd = file->fd;
        return 0;
    case DRM_IOCTL_MODE_ADDFB:
        if (!file->handle || msg->fb.handle != file->handle) return -ENOENT;
        if (file->fb_id) return -EBUSY;
        if (msg->fb.width != dev->width || msg->fb.height != dev->height ||
            msg->fb.pitch != dev->width * 4 || msg->fb.bpp != 32 || msg->fb.depth != 24)
            return -EINVAL;
        if (file->next_id == UINT32_MAX) return -EOVERFLOW;
        file->fb_id = msg->fb.fb_id = ++file->next_id;
        return 0;
    case DRM_IOCTL_MODE_DIRTYFB:
        if (!file->fb_id || msg->dirty.fb_id != file->fb_id) return -ENOENT;
        if (msg->dirty.flags || msg->dirty.num_clips || msg->dirty.clips_ptr) return -EINVAL;
        dev->flush(dev, file->pixels);
        return 0;
    case DRM_IOCTL_MODE_RMFB:
        if (!file->fb_id || msg->fb_id != file->fb_id) return -ENOENT;
        file->fb_id = 0;
        return 0;
    case DRM_IOCTL_MODE_DESTROY_DUMB:
        if (!file->handle || msg->destroy.handle != file->handle) return -ENOENT;
        if (file->fb_id) return -EBUSY;
        release_buffer(file);
        return 0;
    default: return -ENOTTY;
    }
}
static int serve(struct drm_device *dev, int sock) {
    struct drm_file file = {0};
    struct drm_message msg;
    int rc;
    while ((rc = drm_receive(sock, &msg, NULL)) > 0) {
        int fd = -1;
        msg.status = drm_ioctl(dev, &file, &msg, &fd);
        if (drm_send(sock, &msg, fd)) { rc = -1; break; }
    }
    release_buffer(&file);
    return rc;
}
int main(int argc, char **argv) {
    struct udb_user user;
    if (argc < 3 || !udb_user(argv[1], &user) || !user.uid || argv[2][0] != '/') {
        fprintf(stderr, "usage: drm-run USER /absolute/client [args...] (non-root USER)\n");
        return 1;
    }
    struct pci_dev pci;
    struct drm_device dev;
    int rc = bochs_probe(&pci, &dev);
    if (rc) { fprintf(stderr, "drm-run: probe failed (%d)\n", rc); return 1; }
    /* The mappings retain the lease. Drop the control fd and all root IDs
     * before accepting any requests. The client inherits only the IPC end. */
    close(pci.fd);
    if (udb_become(&user) || prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) || chdir(user.home)) {
        perror("drm-run: user");
        return 1;
    }
    struct rlimit limit;
    if (getrlimit(RLIMIT_NOFILE, &limit)) { perror("getrlimit"); return 1; }
    for (rlim_t fd = 3; fd < limit.rlim_cur; fd++) close(fd);
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair)) { perror("socketpair"); return 1; }
    pid_t child = fork();
    if (child < 0) { perror("fork"); return 1; }
    if (!child) {
        close(pair[0]);
        char fd[24];
        snprintf(fd, sizeof(fd), "%d", pair[1]);
        clearenv();
        setenv("AKA_DRM_FD", fd, 1);
        setenv("HOME", user.home, 1);
        setenv("PATH", "/bin:/usr/bin", 1);
        execv(argv[2], argv + 2);
        perror("drm-run: exec");
        _exit(127);
    }
    close(pair[1]);
    rc = serve(&dev, pair[0]);
    close(pair[0]);
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR) return 1;
    return !rc && WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

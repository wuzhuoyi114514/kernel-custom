#define _GNU_SOURCE
#include "protocol.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "drm-demo failed at %d: %s\n", \
    __LINE__, #expr); return 1; } } while (0)
static int sock;
static int request(struct drm_message *m, int *fd) {
    unsigned cmd = m->cmd;
    if (drm_send(sock, m, -1) || drm_receive(sock, m, fd) != 1 || m->cmd != cmd) return -EIO;
    return m->status;
}
int main(void) {
    const char *fd = getenv("AKA_DRM_FD");
    CHECK(fd && getuid() && geteuid());
    sock = atoi(fd);
    struct drm_message msg = {.cmd = AKA_DRM_MODE};
    CHECK(!request(&msg, NULL));
    unsigned w = msg.mode.width, h = msg.mode.height;
    msg = (struct drm_message){.cmd = DRM_IOCTL_GET_CAP, .cap.capability = DRM_CAP_DUMB_BUFFER};
    CHECK(!request(&msg, NULL) && msg.cap.value == 1);
    msg = (struct drm_message){.cmd = DRM_IOCTL_MODE_CREATE_DUMB,
                               .create = {.width = w, .height = h, .bpp = 16}};
    CHECK(request(&msg, NULL) == -EINVAL);
    msg.create.bpp = 32;
    CHECK(!request(&msg, NULL));
    unsigned handle = msg.create.handle;
    size_t size = msg.create.size;
    CHECK(handle && msg.create.pitch == w * 4 && size == (size_t)w * h * 4);
    msg = (struct drm_message){.cmd = DRM_IOCTL_MODE_MAP_DUMB, .map.handle = 0};
    int buffer;
    CHECK(request(&msg, &buffer) == -ENOENT && buffer == -1);
    msg.map.handle = handle;
    CHECK(!request(&msg, &buffer) && buffer >= 0);
    CHECK(ftruncate(buffer, 0) < 0 && errno == EPERM);
    uint32_t *pixels = mmap(NULL, size, PROT_WRITE | PROT_READ, MAP_SHARED, buffer, msg.map.offset);
    CHECK(pixels != MAP_FAILED);
    close(buffer);
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++)
            pixels[y * w + x] = x < w / 2 ? 0x174873 : 0x36c9a1;
    msg = (struct drm_message){.cmd = DRM_IOCTL_MODE_ADDFB,
        .fb = {.width = w, .height = h, .pitch = w * 4, .bpp = 32, .depth = 24, .handle = handle}};
    CHECK(!request(&msg, NULL));
    unsigned fb = msg.fb.fb_id;
    msg = (struct drm_message){.cmd = DRM_IOCTL_MODE_DESTROY_DUMB, .destroy.handle = handle};
    CHECK(request(&msg, NULL) == -EBUSY);
    msg = (struct drm_message){.cmd = DRM_IOCTL_MODE_DIRTYFB, .dirty.fb_id = fb};
    msg.dirty.num_clips = 1;
    CHECK(request(&msg, NULL) == -EINVAL);
    msg.dirty.num_clips = 0;
    CHECK(!request(&msg, NULL));
    msg = (struct drm_message){.cmd = DRM_IOCTL_MODE_RMFB, .fb_id = fb};
    CHECK(!request(&msg, NULL));
    msg = (struct drm_message){.cmd = DRM_IOCTL_MODE_DESTROY_DUMB, .destroy.handle = handle};
    CHECK(!request(&msg, NULL));
    CHECK(request(&msg, NULL) == -ENOENT);
    CHECK(!munmap(pixels, size));
    printf("drm-demo: %ux%u XRGB8888 uid=%u\n", w, h, getuid());
    return 0;
}

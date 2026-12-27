#ifndef AKA_DRM_PROTOCOL_H
#define AKA_DRM_PROTOCOL_H
#include <stdint.h>
#include <sys/ioctl.h>
#include <drm.h>

/* One synchronous request at a time on an inherited AF_UNIX stream.
 * Only fixed-size data crosses the boundary. MAP_DUMB returns a memfd. */
#define AKA_DRM_MODE 1u
struct drm_message {
    uint32_t cmd;
    int32_t status;
    union {
        struct { uint32_t width, height; } mode;
        struct drm_get_cap cap;
        struct drm_mode_create_dumb create;
        struct drm_mode_map_dumb map;
        struct drm_mode_fb_cmd fb;
        struct drm_mode_fb_dirty_cmd dirty;
        uint32_t fb_id;
        struct drm_mode_destroy_dumb destroy;
    };
};
_Static_assert(sizeof(struct drm_message) == 40, "DRM IPC layout");
int drm_send(int socket, struct drm_message *msg, int fd);
int drm_receive(int socket, struct drm_message *msg, int *fd);
#endif

/* A normal Linux libwayland client for the wl_shm desktop path. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "xdg-shell-client.h"

enum { WIDTH=280, HEIGHT=180, BYTES=WIDTH*HEIGHT*4 };
static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_seat *seat;
static struct wl_keyboard *keyboard;
static struct wl_pointer *pointer;
static struct wl_surface *surface;
static struct xdg_surface *xdg;
static struct xdg_toplevel *toplevel;
static struct xkb_context *xkb;
static struct xkb_keymap *keymap;
static struct xkb_state *state;
static struct { struct wl_buffer *buffer; uint32_t *pixels; int busy; } buffers[2];
static uint32_t *pixels;
static int configured, running=1, dirty=1, keys, clicks, announced;
static int list_globals;
static void release(void *data, struct wl_buffer *buffer) {
    (void)buffer; *(int *)data=0;
}
static const struct wl_buffer_listener buffer_listener={.release=release};
static void ping(void *data, struct xdg_wm_base *base, uint32_t serial) {
    (void)data; xdg_wm_base_pong(base,serial);
}
static const struct xdg_wm_base_listener wm_listener={.ping=ping};
static void configure(void *data, struct xdg_surface *object, uint32_t serial) {
    (void)data; xdg_surface_ack_configure(object,serial); configured=dirty=1;
}
static const struct xdg_surface_listener surface_listener={.configure=configure};
static void top_configure(void *data, struct xdg_toplevel *top, int32_t w, int32_t h, struct wl_array *states) {
    (void)data; (void)top; (void)w; (void)h; (void)states;
}
static void close_window(void *data, struct xdg_toplevel *top) {
    (void)data; (void)top; running=0;
}
static const struct xdg_toplevel_listener top_listener={.configure=top_configure,.close=close_window};
static void keymap_event(void *data, struct wl_keyboard *object, uint32_t format, int fd, uint32_t size) {
    (void)data; (void)object;
    if (format!=WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || !size) {close(fd);running=0;return;}
    char *map=mmap(NULL,size,PROT_READ,MAP_PRIVATE,fd,0); close(fd);
    if (map==MAP_FAILED) {running=0;return;}
    struct xkb_keymap *next=xkb_keymap_new_from_string(xkb,map,XKB_KEYMAP_FORMAT_TEXT_V1,0);
    munmap(map,size);
    if (!next) {running=0;return;}
    if (state) xkb_state_unref(state);
    if (keymap) xkb_keymap_unref(keymap);
    keymap=next; state=xkb_state_new(keymap);
    if (!state) running=0;
}
static void keyboard_enter(void *data, struct wl_keyboard *object, uint32_t serial,
                           struct wl_surface *entered, struct wl_array *held) {
    (void)data;(void)object;(void)serial;(void)entered;(void)held;
}
static void keyboard_leave(void *data, struct wl_keyboard *object, uint32_t serial, struct wl_surface *left) {
    (void)data;(void)object;(void)serial;(void)left;
}
static void key_event(void *data, struct wl_keyboard *object, uint32_t serial, uint32_t time,
                      uint32_t key, uint32_t pressed) {
    (void)data;(void)object;(void)serial;(void)time;
    if (!state) return;
    printf("wayland-demo keycode %u %u super=%d\n",key,pressed,
           xkb_state_mod_name_is_active(state,XKB_MOD_NAME_LOGO,XKB_STATE_MODS_EFFECTIVE));
    if (!pressed) return;
    char text[16]={0}; xkb_state_key_get_utf8(state,key+8,text,sizeof text);
    if (text[0]) printf("wayland-demo key %s\n",text);
    keys++; dirty=1;
}
static void modifiers(void *data, struct wl_keyboard *object, uint32_t serial,
                      uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
    (void)data;(void)object;(void)serial;
    if (state) xkb_state_update_mask(state,depressed,latched,locked,0,0,group);
}
static const struct wl_keyboard_listener keyboard_listener={
    .keymap=keymap_event,.enter=keyboard_enter,.leave=keyboard_leave,.key=key_event,.modifiers=modifiers
};
static void pointer_enter(void *data, struct wl_pointer *object, uint32_t serial,
                          struct wl_surface *entered, wl_fixed_t x, wl_fixed_t y) {
    (void)data;(void)object;(void)serial;(void)entered;(void)x;(void)y;
}
static void pointer_leave(void *data, struct wl_pointer *object, uint32_t serial, struct wl_surface *left) {
    (void)data;(void)object;(void)serial;(void)left;
}
static void motion(void *data, struct wl_pointer *object, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    (void)data;(void)object;(void)time;(void)x;(void)y;
}
static void button(void *data, struct wl_pointer *object, uint32_t serial, uint32_t time, uint32_t code, uint32_t pressed) {
    (void)data;(void)object;(void)serial;(void)time;
    printf("wayland-demo button %u %u\n",code,pressed);
    if (pressed) {clicks++;dirty=1;}
}
static void axis(void *data, struct wl_pointer *object, uint32_t time, uint32_t which, wl_fixed_t value) {
    (void)data;(void)object;(void)time;(void)which;(void)value;
}
static const struct wl_pointer_listener pointer_listener={
    .enter=pointer_enter,.leave=pointer_leave,.motion=motion,.button=button,.axis=axis
};
static void capabilities(void *data, struct wl_seat *object, uint32_t caps) {
    (void)data;
    if ((caps&WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard) {
        keyboard=wl_seat_get_keyboard(object);wl_keyboard_add_listener(keyboard,&keyboard_listener,NULL);
    }
    if ((caps&WL_SEAT_CAPABILITY_POINTER) && !pointer) {
        pointer=wl_seat_get_pointer(object);wl_pointer_add_listener(pointer,&pointer_listener,NULL);
    }
}
static const struct wl_seat_listener seat_listener={.capabilities=capabilities};
static void global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
    (void)data;
    if (list_globals) {printf("%u %s v%u\n",name,interface,version);return;}
    if (!strcmp(interface,"wl_compositor")) compositor=wl_registry_bind(registry,name,&wl_compositor_interface,1);
    else if (!strcmp(interface,"wl_shm")) shm=wl_registry_bind(registry,name,&wl_shm_interface,1);
    else if (!strcmp(interface,"xdg_wm_base")) {
        wm=wl_registry_bind(registry,name,&xdg_wm_base_interface,1);xdg_wm_base_add_listener(wm,&wm_listener,NULL);
    } else if (!strcmp(interface,"wl_seat")) {
        seat=wl_registry_bind(registry,name,&wl_seat_interface,1);wl_seat_add_listener(seat,&seat_listener,NULL);
    }
}
static void global_remove(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data;(void)registry;(void)name;
}
static const struct wl_registry_listener registry_listener={.global=global,.global_remove=global_remove};
static void paint(void) {
    for (unsigned i=0;i<2;i++) if (!buffers[i].busy) {
        uint32_t color=clicks?0xffffa345:keys?0xff7c54c4:0xff24b5a5;
        for (unsigned y=0;y<HEIGHT;y++) for (unsigned x=0;x<WIDTH;x++)
            buffers[i].pixels[y*WIDTH+x]=(x>18 && x<WIDTH-18 && y>18 && y<HEIGHT-18)?color:0xff172a44;
        buffers[i].busy=1;
        wl_surface_attach(surface,buffers[i].buffer,0,0);
        wl_surface_damage(surface,0,0,WIDTH,HEIGHT);wl_surface_commit(surface);dirty=0;
        if (!announced) {puts("wayland-demo ready");announced=1;}
        return;
    }
}
int main(int argc, char **argv) {
    list_globals=argc==2 && !strcmp(argv[1],"--globals");
    setvbuf(stdout,NULL,_IOLBF,0);
    xkb=xkb_context_new(0);display=wl_display_connect(NULL);
    if (!xkb || !display) {perror("wayland-demo connect");return 1;}
    struct wl_registry *registry=wl_display_get_registry(display);
    wl_registry_add_listener(registry,&registry_listener,NULL);
    if (wl_display_roundtrip(display)<0) return 1;
    if (list_globals) {
        wl_registry_destroy(registry);wl_display_disconnect(display);xkb_context_unref(xkb);
        return 0;
    }
    if (!compositor || !shm || !wm || !seat) return 1;
    int fd=memfd_create("wayland-demo",MFD_CLOEXEC|MFD_ALLOW_SEALING);
    if (fd<0 || ftruncate(fd,2*BYTES) || fcntl(fd,F_ADD_SEALS,F_SEAL_SHRINK)) return 1;
    pixels=mmap(NULL,2*BYTES,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if (pixels==MAP_FAILED) return 1;
    struct wl_shm_pool *pool=wl_shm_create_pool(shm,fd,2*BYTES);close(fd);
    for (unsigned i=0;i<2;i++) {
        buffers[i].pixels=pixels+i*WIDTH*HEIGHT;
        buffers[i].buffer=wl_shm_pool_create_buffer(pool,i*BYTES,WIDTH,HEIGHT,WIDTH*4,WL_SHM_FORMAT_XRGB8888);
        wl_buffer_add_listener(buffers[i].buffer,&buffer_listener,&buffers[i].busy);
    }
    wl_shm_pool_destroy(pool);surface=wl_compositor_create_surface(compositor);
    xdg=xdg_wm_base_get_xdg_surface(wm,surface);xdg_surface_add_listener(xdg,&surface_listener,NULL);
    toplevel=xdg_surface_get_toplevel(xdg);xdg_toplevel_add_listener(toplevel,&top_listener,NULL);
    xdg_toplevel_set_title(toplevel,"Linux Wayland");xdg_toplevel_set_app_id(toplevel,"akaos.wayland-demo");
    xdg_surface_set_window_geometry(xdg,0,0,WIDTH,HEIGHT);wl_surface_commit(surface);
    while (running) {
        if (configured && dirty) paint();
        if (wl_display_dispatch(display)<0) {running=-1;break;}
    }
    if (keyboard) wl_keyboard_destroy(keyboard);
    if (pointer) wl_pointer_destroy(pointer);
    wl_seat_destroy(seat);
    for (unsigned i=0;i<2;i++) wl_buffer_destroy(buffers[i].buffer);
    xdg_toplevel_destroy(toplevel);xdg_surface_destroy(xdg);wl_surface_destroy(surface);
    xdg_wm_base_destroy(wm);wl_shm_destroy(shm);wl_compositor_destroy(compositor);wl_registry_destroy(registry);
    wl_display_flush(display);wl_display_disconnect(display);
    if (state) xkb_state_unref(state);
    if (keymap) xkb_keymap_unref(keymap);
    xkb_context_unref(xkb);munmap(pixels,2*BYTES);
    puts("wayland-demo closed");return running<0;
}

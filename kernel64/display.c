#include "files.h"
#include <input64.h>
#include <mouse.h>
#include <fb.h>
#include <fbcon.h>
#include <keyboard.h>
#include <usb.h>
extern const uint8_t g_font[95][8];
static struct file *display_owner;

bool display_active(void) { return display_owner != NULL; }

bool display_readable(struct file *f) { return f == display_owner && input_pending(); }

void display_close(struct file *f) {
    if (f != display_owner) return;
    input_grab(false);
    display_owner = NULL;
    wake(WAIT_INPUT, NULL);
    fbcon_clear();
}

static long display_event(struct task *t, uintptr_t ptr, bool wait) {
    struct mouse_event e = {0};
    if (!user_range(t->proc->mm, ptr, sizeof(e), true)) return -EFAULT;
    usb_poll();
    unsigned key = (unsigned char)keyboard_buffer_pop();
    if (key) return key;
    if (!mouse_event_pop(&e)) {
        memcpy((void *)ptr, &e, sizeof(e));
        return 0;
    }
    if (!wait) return -EAGAIN;
    block(t, WAIT_EVENT, NULL);
    return 0;
}

static long display_blit(struct mm *m, uintptr_t pixels, unsigned x, unsigned y,
                         unsigned width, unsigned height) {
    unsigned w = fb_get_width(), h = fb_get_height();
    if (!width || !height || x>=w || y>=h || width>w-x || height>h-y || (uint64_t)width*height>4194304) return -EINVAL;
    if (!user_range(m,pixels,(size_t)width*height*4,false)) return -EFAULT;
    fbcon_set_cursor_visible(false);
    fbcon_invalidate();
    uint32_t *src=(void *)pixels;
    for (unsigned i=0;i<height;i++) {
        uint32_t *dst=(void *)(fb_get_base()+(size_t)(y+i)*fb_get_pitch()+4*x);
        if (fb_native_color(0xff)==0xff) memcpy(dst,src,width*4);
        else for (unsigned j=0;j<width;j++) dst[j]=fb_native_color(src[j]);
        src+=width;
    }
    return 0;
}

long display_ioctl(struct task *t, struct file *f, unsigned cmd, uintptr_t ptr) {
    if (!g_fb_ready) return -ENODEV;
    if (cmd == AKA_WM_ACQUIRE) {
        if ((f->flags & 3) != O_RDWR) return -EBADF;
        if (display_owner && display_owner != f) return -EBUSY;
        struct aka_wm_mode mode = {fb_get_width(), fb_get_height()};
        if (!user_range(t->proc->mm, ptr, sizeof(mode), true)) return -EFAULT;
        memcpy((void *)ptr, &mode, sizeof(mode));
        if (!display_owner) {
            fbcon_set_cursor_visible(false);
            input_grab(true);
            display_owner = f;
        }
        return 0;
    }
    if (display_owner != f) return -EPERM;
    if (cmd == AKA_WM_INPUT) {
        if (!user_range(t->proc->mm, ptr, sizeof(struct aka_input_frame), true)) return -EFAULT;
        usb_poll();
        if (!input_pending()) {
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            block(t, WAIT_EVENT, NULL);
            return 0;
        }
        input_pop((void *)ptr);
        file_changed(f);
        return 0;
    }
    if (cmd == AKA_WM_PRESENT)
        return display_blit(t->proc->mm, ptr, 0, 0, fb_get_width(), fb_get_height());
    return -ENOTTY;
}

long display_call(struct task *t) {
    struct frame *r = &t->regs;
    struct mm *m = t->proc->mm;
    if (!g_fb_ready) return -ENODEV;
    if (display_owner) return -EBUSY;
    if (r->rax == SYS_WM_INFO) {
        struct wm_info info = {.width = fb_get_width(), .height = fb_get_height()};
        if (!user_range(m, r->rbx, sizeof(info), true)) return -EFAULT;
        memcpy(info.font, g_font, sizeof(g_font));
        memcpy((void *)r->rbx, &info, sizeof(info));
        return 0;
    }
    if (r->rax == SYS_WM_EVENT) return display_event(t, r->rbx, r->rcx != 0);
    return display_blit(m, r->rbx, r->rcx, r->rdx, r->rsi, r->rdi);
}

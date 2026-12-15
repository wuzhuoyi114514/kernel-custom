#include "kernel.h"
#include <fb.h>
#include <fbcon.h>
#include <keyboard.h>
#include <usb.h>
extern const uint8_t g_font[95][8];
long display_call(struct task *t) {
    struct frame *r=&t->regs;
    struct mm *m=t->proc->mm;
    if (!g_fb_ready) return -ENODEV;
    unsigned w=fb_get_width(),h=fb_get_height();
    if (r->rax==SYS_WM_INFO) {
        struct wm_info info={.width=w,.height=h};
        if (!user_range(m,r->rbx,sizeof(info),true)) return -EFAULT;
        memcpy(info.font,g_font,sizeof(g_font));
        memcpy((void *)r->rbx,&info,sizeof(info));
        return 0;
    }
    if (r->rax==SYS_WM_EVENT) {
        usb_poll();
        unsigned key=(unsigned char)keyboard_buffer_pop();
        if (key) return key;
        struct mouse_event e={0};
        if (!user_range(m,r->rbx,sizeof(e),true)) return -EFAULT;
        if (!mouse_event_pop(&e)) {memcpy((void*)r->rbx,&e,sizeof(e));return 0;}
        if (!r->rcx) return -EAGAIN;
        block(t,WAIT_EVENT,NULL);return 0;
    }
    unsigned x=r->rcx,y=r->rdx,width=r->rsi,height=r->rdi;
    if (!width || !height || x>=w || y>=h || width>w-x || height>h-y || (uint64_t)width*height>4194304) return -EINVAL;
    if (!user_range(m,r->rbx,(size_t)width*height*4,false)) return -EFAULT;
    fbcon_set_cursor_visible(false);
    fbcon_invalidate();
    uint32_t *src=(void *)r->rbx;
    for (unsigned i=0;i<height;i++) {
        uint32_t *dst=(void *)(fb_get_base()+(size_t)(y+i)*fb_get_pitch()+4*x);
        if (fb_native_color(0xff)==0xff) memcpy(dst,src,width*4);
        else for (unsigned j=0;j<width;j++) dst[j]=fb_native_color(src[j]);
        src+=width;
    }
    return 0;
}

/* The x86-64 desktop is a wl_shm/xdg-shell compositor. The dock starts or
 * restores applications. Clients never write to the physical display. */
#include "wayland_server.h"
#include "desktop_draw.h"
#include <thread64.h>
#include <sys/wait.h>

enum { APPS=3, WINDOWS=8, BAR=30 };
static const char *const labels[APPS]={"Terminal","Files","Notes"};
static const unsigned accent[APPS]={0x68e1c6,0x80baff,0xffc18b};
static struct client clients[WINDOWS];
static int focus=-1,listener,children[APPS],order[WINDOWS];
static char **environment;
static char *display_environment[260];
static int mx,my,buttons,drag=-1,offx,offy;
static bool repaint=true,accelerated;
static uint32_t *background;
static char clock_text[]="00:00";
static int app_id(struct client *c) {
    for (int i=0;i<APPS;i++) if (!strcmp(c->title,labels[i])) return i;
    return -1;
}
static bool visible(int i) {return i>=0 && clients[i].mapped && !clients[i].minimized;}
static void select_window(int index) {
    focus=index;
    repaint=true;
    if (index>=0) {
        clients[index].minimized=false;
        int i=0;
        while (i<WINDOWS && order[i]!=index) i++;
        if (i<WINDOWS) {
            for (;i<WINDOWS-1;i++) order[i]=order[i+1];
            order[WINDOWS-1]=index;
        }
    }
    for (int i=0;i<WINDOWS;i++) {
        struct client *c=&clients[i];
        if (!c->keyboard || c->input.fd<0 || !c->surface) continue;
        bool next=i==index && visible(i);
        if (next==c->entered) continue;
        if (next) {
            SEND(c->input.fd,c->keyboard,1,++serial,c->surface,0);
            SEND(c->input.fd,c->keyboard,4,++serial,0,0,0,0);
        } else SEND(c->input.fd,c->keyboard,2,++serial,c->surface);
        c->entered=next;
    }
}
static void next_window(void) {
    for (int i=WINDOWS-1;i>=0;i--) if (visible(order[i])) {select_window(order[i]);return;}
    select_window(-1);
}
static void start_app(int id) {
    for (int i=0;i<WINDOWS;i++) if (clients[i].mapped && app_id(&clients[i])==id) {
        select_window(i);return;
    }
    if (children[id]>0) return;
    int pid=sys_fork();
    if (!pid) {
        sys_close(listener);
        for (int i=0;i<WINDOWS;i++) if (clients[i].input.fd>=0) sys_close(clients[i].input.fd);
        char *args[]={"/usr/bin/wayland_client",(char*)labels[id],NULL};
        sys_execve(args[0],args,environment);sys_exit(1);
    }
    children[id]=pid;
}
static void disconnect_window(int i) {
    struct client *c=&clients[i];
    if (c->input.fd>=0) sys_close(c->input.fd);
    release_pool(c);memset(c,0,sizeof(*c));c->input.fd=-1;
    if (drag==i) drag=-1;
    if (focus==i) next_window();
    repaint=true;
}
static void key_event(int key) {
    if (key=='\t') {
        for (int j=0;j<WINDOWS;j++) if (visible(order[j])) {select_window(order[j]);break;}
        return;
    }
    if (!visible(focus)) return;
    struct client *c=&clients[focus];
    if (!c->keyboard) return;
    if (key==127) key=8;
    for (int shift=0;shift<=1;shift++) for (unsigned code=1;code<=108;code++) {
        if (key_char(code,shift)!=key) continue;
        unsigned time=now_ms(),id=c->keyboard;
        int fd=c->input.fd;
        if (shift) SEND(fd,id,4,++serial,1,0,0,0);
        SEND(fd,id,3,++serial,time,code,1);
        SEND(fd,id,3,++serial,time,code,0);
        if (shift) SEND(fd,id,4,++serial,0,0,0,0);
        return;
    }
}
static int hit_test(void) {
    for (int j=WINDOWS-1;j>=0;j--) {
        int i=order[j];struct client *c=&clients[i];
        if (visible(i) && mx>=c->x && mx<c->x+c->width && my>=c->y && my<c->y+BAR+c->height) return i;
    }
    return -1;
}
static bool mouse_event(struct mouse_event m) {
    mx=clamp(mx+m.dx,0,screen.width-1);my=clamp(my+m.dy,0,screen.height-1);
    int changed=buttons^m.buttons;
    buttons=m.buttons;
    bool press=changed&buttons&1;
    if (!(buttons&1)) drag=-1;
    int hit=hit_test();
    if (drag>=0) {
        struct client *c=&clients[drag];
        c->x=clamp(mx-offx,3,clamp(screen.width-c->width-3,3,screen.width));
        c->y=clamp(my-offy,42,clamp(screen.height-c->height-BAR-74,42,screen.height));
        hit=-1;
    } else if (press && my<36 && mx>=screen.width-75) return false;
    else if (press && my>=screen.height-62 && my<screen.height-12) {
        int pos=mx-(screen.width/2-174);
        if (pos>=0 && pos<348) start_app(pos/116);
    } else if (press && hit>=0) {
        struct client *c=&clients[hit];
        select_window(hit);
        if (my<c->y+BAR) {
            int right=c->x+c->width-mx;
            if (right<=28) SEND(c->input.fd,c->toplevel,1);
            else if (right<=55) {c->minimized=true;next_window();}
            else {drag=hit;offx=mx-c->x;offy=my-c->y;}
        }
    }
    for (int i=0;i<WINDOWS;i++) {
        struct client *c=&clients[i];
        if (!c->pointer || c->input.fd<0) continue;
        int fd=c->input.fd;unsigned id=c->pointer;
        bool inside=hit==i && visible(i) && my>=c->y+BAR;
        bool sent=inside!=c->hovered;
        if (inside) {
            unsigned x=(mx-c->x)*256,y=(my-c->y-BAR)*256;
            if (!c->hovered) SEND(fd,id,0,++serial,c->surface,x,y);
            if (m.dx || m.dy) SEND(fd,id,2,now_ms(),x,y);
            for (int b=0;b<3;b++) if (changed&(1<<b)) SEND(fd,id,3,++serial,now_ms(),272+b,(buttons>>b)&1);
            if (m.wheel) SEND(fd,id,4,now_ms(),0,-m.wheel*2560);
            sent=sent || m.dx || m.dy || (changed&7) || m.wheel;
        } else if (c->hovered) SEND(fd,id,1,++serial,c->surface);
        if (sent && c->pointer_version>=5) SEND(fd,id,5);
        c->hovered=inside;
    }
    repaint=true;return true;
}
static void prepare_background(void) {
    int w=screen.width,h=screen.height;
    background=mmap(NULL,w*h*4,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if (background==MAP_FAILED) return;
    screen.width=right=320;screen.height=bottom=200;top=left=0;
    wallpaper();screen.width=w;screen.height=h;
    int rc;
    __asm__ volatile("int $0x80":"=a"(rc):"a"(SYS_GPU_SCALE),"b"(pixels),"c"(background),"d"(w),"S"(h):"memory");
    if (!rc) {accelerated=true;return;}
    right=w;
    for (top=0;top<h;top=bottom) {
        bottom=clamp(top+65536/w,top,h);
        wallpaper();memcpy(background+top*w,pixels,(bottom-top)*w*4);
    }
}
static void draw_window(int index) {
    if (!visible(index)) return;
    struct client *c=&clients[index];int id=app_id(c);
    int x=c->x,y=c->y,w=c->width,h=c->height;
    unsigned color=accent[id<0?0:id];
    panel(x-1,y+5,w+7,h+BAR+3,0x21223f);
    panel(x-2,y-2,w+4,h+BAR+4,index==focus?color:0x54607a);
    panel(x,y,w,h+BAR,index==focus?0x19273d:0x35435a);
    fill(x+12,y+11,7,7,color);
    text(x+28,y+11,c->title,1,0xffffff);
    text(x+w-46,y+9,"_",1,0xdde9f6);text(x+w-19,y+11,"X",1,0xffac9e);
    for (int row=clamp(top-y-BAR,0,h);row<h && row+y+BAR<bottom;row++)
        for (int col=0;col<w && x+col<right;col++) {
            unsigned src=c->image[row*w+col],alpha=src>>24;
            unsigned *dst=pixels+(row+y+BAR-top)*right+x+col;
            if (alpha==255) *dst=src&0xffffff;
            else if (alpha) {
                unsigned rgb=0;
                for (unsigned shift=0;shift<=16;shift+=8) {
                    unsigned value=((src>>shift)&255)+(((*dst>>shift)&255)*(255-alpha)+127)/255;
                    rgb|=(value>255?255:value)<<shift;
                }
                *dst=rgb;
            }
        }
}
static bool render_desktop(void) {
    int w=screen.width,h=screen.height;left=0;right=w;
    for (top=0;top<h;top=bottom) {
        bottom=clamp(top+65536/w,top,h);
        if (background!=MAP_FAILED) memcpy(pixels,background+top*w,(bottom-top)*w*4);
        else wallpaper();
        fill(0,0,w,36,0x142038);
        text(20,14,"AKAOS",1,0x8ceace);
        text(134,14,accelerated?"Wayland   /   VirGL":"Wayland",1,0xd3deef);
        center(w/2,14,clock_text,1,0xffffff);
        if (w>700) text(w-285,14,"Tab  Switch     Esc  Shell",1,0xb7c7de);
        text(w-63,14,"Exit",1,0xffc18b);
        for (int i=0;i<WINDOWS;i++) draw_window(order[i]);
        int x=w/2-174,y=h-62;
        panel(x-6,y-5,360,56,0x16223a);
        for (int i=0;i<APPS;i++,x+=116) {
            bool active=visible(focus) && app_id(&clients[focus])==i;
            panel(x,y,112,46,active?0x405471:0x243450);
            panel(x+9,y+13,20,20,accent[i]);
            text(x+15,y+19,i==0?">":i==1?"/":"=",1,0x142038);
            text(x+37,y+19,labels[i],1,0xffffff);
            if (children[i]>0) fill(x+43,y+40,26,2,accent[i]);
        }
        for (int i=0;i<16;i++) {
            fill(mx,my+i,i*2/3+2,1,0x101d34);
            if (i>1 && i<14) fill(mx+1,my+i,i*2/3,1,0xffffff);
        }
        if (sys_wm_blit(pixels,0,top,w,bottom-top)) return false;
    }
    repaint=false;return true;
}
static bool serve_desktop(void) {
    bool announced=false;
    unsigned last=now_ms()-40,last_clock=now_ms()-1000;
    for (;;) {
        struct mouse_event m;
        for (int i=0;i<32;i++) {
            int key=sys_wm_event(&m,0);
            if (key<0) break;
            if (key==27 || key==3) return true;
            if (key) key_event(key);
            else if (!mouse_event(m)) return true;
        }
        int mapped=0;
        for (int i=0;i<APPS;i++)
            if (children[i]>0 && sys_waitpid(children[i],NULL,WNOHANG)>0) {children[i]=0;repaint=true;}
        for (int i=0;i<WINDOWS;i++) {
            struct client *c=&clients[i];
            if (c->input.fd<0) {
                int fd=accept(listener,NULL,NULL);
                if (fd<0) continue;
                c->input.fd=fd;
            }
            bool was=c->mapped;
            if (!serve(c)) {disconnect_window(i);continue;}
            if (c->mapped && !was) {
                int id=app_id(c);
                c->x=clamp(screen.width/2+(id==0?-375:id==1?40:-130),4,clamp(screen.width-c->width-4,4,screen.width));
                c->y=clamp(screen.height/2+(id==2?4:id==1?-265:-202),43,clamp(screen.height-c->height-BAR-76,43,screen.height));
                select_window(i);
            }
            if (c->dirty) {repaint=true;c->dirty=false;}
            mapped+=c->mapped && app_id(c)>=0;
        }
        unsigned now=now_ms();
        if (now-last_clock>=1000) {
            struct timespec ts={0};clock_gettime(CLOCK_REALTIME,&ts);
            int hr=ts.tv_sec/3600%24,min=ts.tv_sec/60%60;
            if (clock_text[4]!='0'+min%10 || !announced) repaint=true;
            clock_text[0]='0'+hr/10;clock_text[1]='0'+hr%10;clock_text[3]='0'+min/10;clock_text[4]='0'+min%10;
            last_clock=now;
        }
        if (repaint && now-last>=40) {
            if (!announced && mapped==APPS) {
                for (int i=0;i<WINDOWS;i++) if (app_id(&clients[i])==2) select_window(i);
            }
            if (!render_desktop()) return false;
            if (!announced && mapped==APPS) {
                /* Serial also serves as the textual system log. Redraw the
                 * area touched by the console on the next frame. */
                message(accelerated?"desktop ready (virgl)\n":"desktop ready (GOP)\n");
                announced=true;repaint=true;
            }
            last=now;
        }
        for (int i=0;i<WINDOWS;i++) {
            struct client *c=&clients[i];
            if (!repaint && c->mapped && c->frame &&
                (!SEND(c->input.fd,c->frame,0,now) || !delete_id(c,&c->frame))) disconnect_window(i);
        }
        nanosleep(&(struct timespec){0,10000000},NULL);
    }
}
int main(int argc,char **argv,char **envp) {
    (void)argc;(void)argv;
    unsigned count=0;
    for (unsigned i=0;envp && envp[i] && count<256;i++)
        if (strncmp(envp[i],"WAYLAND_DISPLAY=",16) && strncmp(envp[i],"XDG_RUNTIME_DIR=",16))
            display_environment[count++]=envp[i];
    display_environment[count++]="WAYLAND_DISPLAY=/tmp/wayland-compositor-0";
    display_environment[count++]="XDG_RUNTIME_DIR=/tmp";
    environment=display_environment;
    if (sys_wm_info(&screen) || screen.width<480 || screen.height<380 || screen.width>4096 || screen.height>2160) return 1;
    listener=socket(AF_UNIX,SOCK_STREAM,0);
    if (listener<0 || bind(listener,(const struct sockaddr *)&display_addr,sizeof(display_addr)) || listen(listener,WINDOWS)) return 1;
    for (int i=0;i<WINDOWS;i++) {clients[i].input.fd=-1;order[i]=i;}
    output_width=screen.width;output_height=screen.height;
    mx=screen.width/2;my=screen.height/2;
    prepare_background();
    for (int i=0;i<APPS;i++) start_app(i);
    bool ok=serve_desktop();
    sys_close(listener);
    for (int i=0;i<WINDOWS;i++) if (clients[i].input.fd>=0 && clients[i].toplevel) SEND(clients[i].input.fd,clients[i].toplevel,1);
    unsigned start=now_ms();
    for (int i=0;i<APPS;i++) if (children[i]>0) {
        while (!sys_waitpid(children[i],NULL,WNOHANG)) {
            if (now_ms()-start>1000) {sys_kill(children[i],9);sys_waitpid(children[i],NULL,0);break;}
            sys_yield();
        }
    }
    for (int i=0;i<WINDOWS;i++) disconnect_window(i);
    if (background && background!=MAP_FAILED) munmap(background,screen.width*screen.height*4);
    sys_clear();message("desktop closed\n");return !ok;
}

/* Virtio 1.x PCI control queue + virgl. Keep the firmware display as the
 * scanout so a failed 3D context never takes the console down with it.
 * The only exported operation is an XRGB image scale. Guests cannot supply
 * raw command streams, resource handles or DMA addresses. */
#include "kernel.h"
#include <pci.h>
#include <fb.h>
#include <pit.h>

struct common {
    uint32_t device_select, device_features, driver_select, driver_features;
    uint16_t msix, queues;
    uint8_t status, generation;
    uint16_t select, size, vector, enable, offset;
    uint64_t desc, avail, used;
};
struct desc {uint64_t address;uint32_t length;uint16_t flags,next;};
struct header {uint32_t op, flags;uint64_t fence;uint32_t context, padding;};
struct packet {struct header header;uint32_t words[64];};
struct used {uint16_t flags,idx;struct {uint32_t id,length;} entries[8];};
static _Alignas(4096) struct desc descriptors[8];
static _Alignas(4096) volatile struct used used;
static _Alignas(4096) volatile uint16_t avail[10];
static _Alignas(4096) struct packet request,response;
static volatile uint16_t *notify;
static unsigned width,height;
static uint32_t *input,*output;
static bool online;
static uint64_t fence;
static uint32_t config(struct pci_device *dev,unsigned reg) {
    return pci_read_config_dword(dev->bus,dev->dev,dev->func,reg);
}
static bool setup_queue(struct pci_device *dev) {
    volatile struct common *cfg=NULL;
    uintptr_t doorbell=0;
    uint32_t multiplier=0,length=0;
    pci_enable_device(dev);
    unsigned cap=config(dev,PCI_CAP_PTR)&252;
    for (unsigned i=0;cap>=64 && cap<=240 && i<48;i++) {
        uint32_t header=config(dev,cap),type=header>>24;
        if ((header&255)==9 && (type==1 || type==2)) {
            unsigned index=config(dev,cap+4)&255;
            if (index>=6 || (dev->bar[index]&1)) return false;
            uintptr_t base=dev->bar[index]&~15u;
            if ((dev->bar[index]&6)==4 && index<5) base|=(uint64_t)dev->bar[index+1]<<32;
            uint32_t offset=config(dev,cap+8),len=config(dev,cap+12);
            if (base<LOW_END || base>=max_phys || len>0x100000 || !paging_map_mmio64(base+offset,len)) return false;
            if (type==1 && len>=sizeof(*cfg)) cfg=(void *)(base+offset);
            if (type==2 && cap<=236) {doorbell=base+offset;multiplier=config(dev,cap+16);length=len;}
        }
        cap=(header>>8)&252;
    }
    if (!cfg || !doorbell) return false;
    cfg->status=0;
    for (unsigned i=0;cfg->status;i++) if (i>=100 || !pit_delay_ms(1)) return false;
    cfg->status=3;
    for (unsigned i=0;i<2;i++) {
        cfg->device_select=i;
        if (!(cfg->device_features&1)) return false; /* VIRGL and VERSION_1 */
        cfg->driver_select=i;cfg->driver_features=1;
    }
    cfg->status=11;
    if (!(cfg->status&8)) return false;
    cfg->select=0;
    uint64_t off=(uint64_t)cfg->offset*multiplier;
    if (off+2>length || cfg->size<8 || cfg->enable) return false;
    notify=(void *)(doorbell+off);
    avail[0]=1;
    cfg->size=8;cfg->desc=(uintptr_t)descriptors;cfg->avail=(uintptr_t)avail;cfg->used=(uintptr_t)&used;
    cfg->enable=1;
    cfg->status=15;
    return true;
}
/* Commands run under the kernel lock. An ordered response is required
 * before allowing a user process to read the destination or reuse DMA. */
static bool send(unsigned op, unsigned context, const uint32_t *words, unsigned bytes) {
    if (bytes>sizeof(request.words)) return false;
    request.header=(struct header){op,1,++fence,context,0};
    memcpy(request.words,words,bytes);
    response.header.op=0;
    descriptors[0]=(struct desc){(uintptr_t)&request,sizeof(struct header)+bytes,1,1};
    descriptors[1]=(struct desc){(uintptr_t)&response,sizeof(response),2,0};
    uint16_t index=avail[1];
    avail[2+index%8]=0;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    avail[1]=index+1;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    *notify=0;
    for (unsigned i=0;i<4000000;i++) {
        if (used.idx==(uint16_t)(index+1)) {
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (used.entries[index%8].id==0 && used.entries[index%8].length>=sizeof(struct header) &&
                response.header.op==0x1100 && response.header.fence==fence) return true;
            break;
        }
        __asm__ volatile("pause");
    }
    print("virgl command %x failed, response %x\n",(uint64_t)op,(uint64_t)response.header.op);
    online=false;
    return false;
}
#define COMMAND(op,ctx,...) send(op,ctx,(uint32_t[]){__VA_ARGS__},sizeof((uint32_t[]){__VA_ARGS__}))
static bool texture(unsigned id,uint32_t *data,unsigned w,unsigned h) {
    return COMMAND(0x204,0,id,2,2,10,w,h,1,1,0,0,1,0) && /* TEXTURE_2D, B8G8R8X8 */
        COMMAND(0x106,0,id,1,(uintptr_t)data,(uintptr_t)data>>32,w*h*4,0) &&
        COMMAND(0x202,1,id,0);
}
static bool scale(void) {
    /* TRANSFER_TO_HOST_3D, SUBMIT_3D with VIRGL_CCMD_BLIT and linear
     * filtering, then TRANSFER_FROM_HOST_3D. Both resources use Y_0_TOP. */
    return COMMAND(0x205,1,0,0,0,320,200,1,0,0,1,0,1280,0) &&
        COMMAND(0x207,1,22*4,0,16|(21<<16),0x10f,0,0,
                2,0,2,0,0,0,width,height,1, 1,0,2,0,0,0,320,200,1) &&
        COMMAND(0x206,1,0,0,0,width,height,1,0,0,2,0,width*4,0);
}
void gpu_init(void) {
    struct pci_device *dev=pci_find_device(0x1af4,0x1050);
    if (!dev || !g_fb_ready) return;
    width=fb_get_width();height=fb_get_height();
    if (width<320 || height<200 || width>2560 || height>1600 || !setup_queue(dev)) return;
    input=alloc_pages(UP(320*200*4)/PAGE);
    output=alloc_pages(UP(width*height*4)/PAGE);
    uint32_t ctx[18]={4,0,0x736f6761};
    if (!input || !output || !send(0x200,1,ctx,sizeof(ctx)) || !texture(1,input,320,200) ||
        !texture(2,output,width,height)) return;
    for (unsigned i=0;i<320*200;i++) input[i]=i<320*100 ? 0x123456 : 0xabcde0;
    if (!scale() || (output[0]&0xffffff)!=input[0] || (output[width*height-1]&0xffffff)!=input[63999]) {
        print("virgl readback rejected %x %x\n",(uint64_t)output[0],(uint64_t)output[width*height-1]);
        return;
    }
    online=true;
    print("virtio-gpu virgl BLIT readback OK %ux%u\n",(uint64_t)width,(uint64_t)height);
}
long gpu_scale(struct task *t) {
    if (!online) return -ENODEV;
    struct mm *m=t->proc->mm;
    uintptr_t src=t->regs.rbx, dst=t->regs.rcx;
    if (t->regs.rdx!=width || t->regs.rsi!=height || !user_range(m,src,320*200*4,false) ||
        !user_range(m,dst,width*height*4,true)) return -EFAULT;
    memcpy(input,(void *)src,320*200*4);
    if (!scale()) return -EIO;
    memcpy((void *)dst,output,width*height*4);
    return 0;
}

/* AC'97 front DAC, 48 kHz signed 16-bit stereo. One descriptor per page.
 * The last valid index is published only after copying the PCM samples. */
#include "files.h"
#include <pci.h>
#include <pit.h>

static _Alignas(128) struct { uint32_t addr, samples; } bdl[32];
_Static_assert(sizeof(bdl)==256, "AC97 descriptors");
static uint16_t pcm;
static unsigned tail;
static bool started, queued;
static uint64_t last_progress;
static uint8_t previous;
void audio_init(void) {
    struct pci_device *p = pci_find_device(0x8086,0x2415);
    if (!p || !(p->bar[0]&1) || !(p->bar[1]&1) || p->bar[0]>65535 || p->bar[1]>65535) return;
    pci_enable_device(p);
    unsigned mixer=p->bar[0]&~3, bus=p->bar[1]&~3;
    if (!mixer || !bus) return;
    outl(bus+0x2c,2);
    for (int i=0; !(inl(bus+0x30)&0x100); i++) if (i==500 || !pit_delay_ms(1)) return;
    outw(mixer,0);
    if (!pit_delay_ms(2)) return;
    outw(mixer+2,0); outw(mixer+0x18,0x0808);
    outb(bus+0x1b,0); outb(bus+0x1b,2);
    for (int i=0; inb(bus+0x1b)&2; i++) if (i==100 || !pit_delay_ms(1)) return;
    for (unsigned i=0;i<COUNT(bdl);i++) {
        bdl[i].addr=(uintptr_t)pmm_alloc_page();
        if (!bdl[i].addr) return;
    }
    pcm=bus+0x10;
    outl(pcm,(uintptr_t)bdl);
    print("AC97 PCM 48000 Hz stereo ready\n");
}
void audio_tick(void) {
    if (!pcm || !queued) return;
    /* Extending LVI automatically resumes a halted stream. Rewriting RUN
     * here as well would advance the hardware to a second descriptor. */
    outb(pcm+5,(tail+31)&31);
    if (!started) { outb(pcm+11,1); started=true; }
    queued=false;
}
bool audio_present(void) {return pcm!=0;}
int audio_write(struct task *t, struct file *f, void *data, unsigned len) {
    if (!pcm) return -ENODEV;
    if (len%4) return -EINVAL;
    unsigned current=inb(pcm+4)&31, status=inw(pcm+6);
    if (current!=previous) {previous=current; last_progress=ticks;}
    if (((tail+1)&31)==current && (queued || (started && !(status&1)))) {
        if (ticks-last_progress>2*HZ) return -EIO;
        if (f->flags&O_NONBLOCK) return -EAGAIN;
        block(t,WAIT_EVENT,NULL);
        return 0;
    }
    len=MIN(len,PAGE);
    memcpy((void *)(uintptr_t)bdl[tail].addr,data,len);
    bdl[tail].samples=len/2;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    queued=true;
    tail=(tail+1)&31;
    if (!started || (status&1)) last_progress=ticks;
    return len;
}

/* Optional COM2 for an external ESP-AT module, separate from the console. */
#define UART 0x2f8
static bool uart_busy;
bool uart_open(void) {
    if (uart_busy || inb(UART+5)==255) return false;
    outb(UART+1,0); outb(UART+3,128); outb(UART,1); outb(UART+1,0);
    outb(UART+3,3); outb(UART+2,7); outb(UART+4,3);
    return uart_busy=true;
}
void uart_close(void) {uart_busy=false;}
int uart_io(struct task *t,struct file *f,uint8_t *buf,unsigned n,bool write) {
    unsigned i=0;
    while (i<n && i<512 && (inb(UART+5)&(write?32:1))) {
        if (write) outb(UART,buf[i]); else buf[i]=inb(UART);
        i++;
    }
    if (!i) {
        if (f->flags&O_NONBLOCK) return -EAGAIN;
        block(t,WAIT_EVENT,NULL);
    }
    return i;
}

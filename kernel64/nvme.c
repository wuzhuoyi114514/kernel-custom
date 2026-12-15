/* Polled NVMe NVM command set. One controller, namespace 1, one in-flight
 * command. The kernel lock serializes access to both queues and the PRP. */
#include "kernel.h"
#include <disk.h>
#include <pci.h>
#include <pit.h>

enum { DEPTH = 16, CAP = 0, INTMS = 3, CC = 5, CSTS = 7, AQA = 9, ASQ = 10, ACQ = 12 };
struct request {
    uint32_t opcode, ns;
    uint64_t reserved, metadata, prp, next;
    uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15;
};
_Static_assert(sizeof(struct request) == 64, "NVMe SQE");
struct queue {
    struct request *sq;
    volatile uint32_t (*cq)[4];
    unsigned head, tail, phase;
};
static struct queue queues[2];
static volatile uint32_t *regs, *doorbell;
static unsigned stride;
static uint64_t sectors;
static uint8_t *bounce;
static bool failed, dirty;

static bool ready(unsigned state) {
    for (int i = 0; i < 5000; i++) {
        if ((regs[CSTS] & 1) == state) return true;
        if (!pit_delay_ms(1)) break;
    }
    return false;
}
static bool submit(unsigned id, struct request cmd) {
    if (failed) return false;
    struct queue *q = &queues[id];
    unsigned cid = q->tail;
    cmd.opcode |= cid << 16;
    q->sq[cid] = cmd;
    q->tail = (cid + 1) % DEPTH;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    doorbell[2 * id * stride] = q->tail;
    for (unsigned i = 0; i < 5000000; i++) {
        uint32_t status = q->cq[q->head][3];
        if (((status >> 16) & 1) == q->phase) {
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if ((status & 65535) != cid || q->cq[q->head][2] >> 16 != id) break;
            if (++q->head == DEPTH) { q->head = 0; q->phase ^= 1; }
            doorbell[(2 * id + 1) * stride] = q->head;
            return !(status >> 17);
        }
        if (regs[CSTS] & 2) break;
        __asm__ volatile("pause");
    }
    /* Do not recycle DMA buffers after losing a completion. */
    failed = true;
    return false;
}
bool nvme_init(void) {
    pci_init();
    struct pci_device *p = pci_find_class_progif(1, 8, 2);
    if (!p || (p->bar[0] & 1)) return false;
    uintptr_t base = p->bar[0] & ~15u;
    if ((p->bar[0] & 6) == 4) base |= (uint64_t)p->bar[1] << 32;
    if (base < LOW_END || !paging_map_mmio64(base, 8192)) return false;
    pci_enable_device(p);
    regs = (void *)base;
    stride = 1u << (regs[CAP + 1] & 15);
    if ((regs[CAP] & 65535) < DEPTH - 1 || !(regs[1] & 32) || (regs[1] & 0xf0000) || stride > 256)
        return false;
    doorbell = regs + 1024;
    regs[CC] = 0;
    if (!ready(0)) return false;
    regs[INTMS] = ~0u;
    for (int i = 0; i < 2; i++) {
        struct queue *q = &queues[i];
        q->sq = pmm_alloc_page(); q->cq = pmm_alloc_page(); q->phase = 1;
        if (!q->sq || !q->cq) return false;
        memset((void *)q->cq, 0, PAGE);
    }
    bounce = pmm_alloc_page();
    if (!bounce) return false;
    regs[AQA] = (DEPTH - 1) * 0x10001;
    regs[ASQ] = (uintptr_t)queues[0].sq; regs[ASQ+1] = 0;
    regs[ACQ] = (uintptr_t)queues[0].cq; regs[ACQ+1] = 0;
    regs[CC] = 1 | (6 << 16) | (4 << 20);
    if (!ready(1) || !submit(0, (struct request){.opcode=6, .ns=1, .prp=(uintptr_t)bounce})) return false;
    unsigned fmt = bounce[26] & 15;
    uint8_t *lba = bounce + 128 + fmt * 4;
    if (fmt > bounce[25] || lba[0] || lba[1] || lba[2] != 9 || (bounce[26] & 0x60)) return false;
    uint64_t count;
    memcpy(&count, bounce, sizeof(count));
    if (!count || !submit(0, (struct request){.opcode=5, .prp=(uintptr_t)queues[1].cq,
             .cdw10=1 | ((DEPTH - 1) << 16), .cdw11=1}) ||
        !submit(0, (struct request){.opcode=1, .prp=(uintptr_t)queues[1].sq,
             .cdw10=1 | ((DEPTH - 1) << 16), .cdw11=0x10001})) return false;
    sectors = count;
    print("NVMe namespace 1 sectors=%u\n", sectors);
    return true;
}
bool nvme_io(uint32_t lba, void *data, uint32_t n, bool write) {
    if (failed || !data || !n || n > PAGE/512 || (uint64_t)lba + n > sectors) return false;
    if (write) memcpy(bounce, data, n * 512);
    if (!submit(1, (struct request){.opcode=write ? 1 : 2, .ns=1, .prp=(uintptr_t)bounce,
                                    .cdw10=lba, .cdw12=n-1})) return false;
    if (write) dirty = true;
    else memcpy(data, bounce, n * 512);
    return true;
}
bool nvme_sync(void) {
    if (dirty && !submit(1, (struct request){.ns=1})) return false;
    dirty = false;
    return !failed;
}

/* Exercise production procfs formatting, byte-range reads and open snapshots. */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "../fs/procfs.c"

task_t tasks[MAX_TASKS];
task_t *current_task;
struct net_status net = {.enabled = true, .present = true, .link = true, .ip = 0x0a00020f};
static vfs_fs_type_t *registered;
static mount_entry_t mounts[2];
static unsigned polls, allocations, frees;
static int allocation_failure;
void *kmalloc(size_t size) { if (allocation_failure) return NULL; allocations++; return malloc(size); }
void kfree(void *p) { frees++; free(p); }
void vfs_register_fs_type(vfs_fs_type_t *type) { registered = type; }
uint32_t vfs_mount_count(void) { return 2; }
const mount_entry_t *vfs_mount_get(uint32_t idx) { return &mounts[idx]; }
void tty_write(const char *buf, int len) { (void)buf; (void)len; }
void usb_poll(void) { polls++; }
void usb_input_status(struct usb_input_status *s) {
    memset(s, 0, sizeof(*s)); s->running = 1; s->keyboards = 2; s->mice = 1;
    s->xhci = 1; s->uhci = 3;
    s->pci_id = 0xA2AF8086; s->mmio_low = 0xF7210000;
}
void keyboard_get_status(struct keyboard_status *s) {
    s->ps2_initialized = 1; s->ps2_scancodes = UINT32_MAX; s->usb_scancodes = 30;
}
void memory_get_stats(struct memory_stats *s) {
    *s = (struct memory_stats){65536,32768,128u*1024u*1024u,524288,500000};
}
static void check_snapshot(vfs_node_t *node, const char *expected) {
    uint8_t *data = NULL; uint32_t size = 0;
    assert(!node->fs->ops->snapshot(node, &data, &size));
    assert(size == strlen(expected) && !memcmp(data, expected, size));
    kfree(data);
}
int main(void) {
    static const char *const expected_names[] = {
        "version", "uptime", "meminfo", "mounts", "tasks", "input", "net"
    };
    procfs_register(); assert(registered && !strcmp(registered->name,"procfs"));
    vfs_filesystem_t *fs; vfs_node_t root;
    assert(registered->mount(registered,NULL,0,&fs,&root));
    assert(root.type == VFS_TYPE_DIR && root.mode == 0040555);
    assert(!fs->ops->write && !fs->ops->create && !fs->ops->mkdir && !fs->ops->truncate);
    mounts[0].used = mounts[1].used = 1; mounts[0].type = mounts[1].type = registered;
    strcpy(mounts[0].mountpoint,"/proc"); mounts[0].flags = MS_RDONLY|MS_NOEXEC;
    strcpy(mounts[1].mountpoint,"/with space\\slash");
    tasks[0].pid = UINT32_MAX; tasks[0].state = TASK_RUNNING; strcpy(tasks[0].name,"sh.elf");
    const unsigned files = sizeof(expected_names) / sizeof(*expected_names);
    for (uint32_t i=0; i<files; i++) {
        uint32_t cookie=i; struct dirent ent; assert(fs->ops->readdir(&root,&cookie,&ent));
        assert(cookie == i+1 && !strcmp(ent.d_name,expected_names[i]) && ent.d_type == 8);
        vfs_node_t node; assert(fs->ops->lookup(&root,ent.d_name,&node));
        assert(node.mode == 0100444 && node.size == 0);
        uint8_t *data; uint32_t size;
        assert(!fs->ops->snapshot(&node,&data,&size)); assert(size && size <8192);
        for (uint32_t step=1; step<18; step++) {
            for(uint32_t at=0; at<size; at+=step) {
                uint8_t fragment[17];
                int got=fs->ops->read(&node,at,step,fragment);
                uint32_t expected=size-at < step ? size-at : step;
                assert(got == (int)expected && !memcmp(fragment,data+at,expected));
            }
        }
        uint8_t canary=0xDD;
        assert(!fs->ops->read(&node,size,1,&canary));
        assert(!fs->ops->read(&node,UINT32_MAX,16,&canary)); assert(canary == 0xDD);
        assert(!fs->ops->read(&node,0,0,NULL));
        assert(fs->ops->read(&node,0,1,NULL)<0);
        kfree(data);
    }
    uint32_t cookie=files; struct dirent ent; assert(!fs->ops->readdir(&root,&cookie,&ent));
    vfs_node_t node;
    assert(!fs->ops->lookup(&root,"missing",&node));
    assert(fs->ops->lookup(&root,"mounts",&node));
    check_snapshot(&node,"none /proc procfs ro,noexec 0 0\nnone /with\\040space\\134slash procfs rw 0 0\n");
    /* If a future report exceeds its bounded snapshot buffer, opening it
     * must fail and free the buffer instead of silently publishing a prefix. */
    static char long_name[8200];
    memset(long_name, 'x', sizeof(long_name)-1);
    registered->name=long_name;
    uint8_t *overflow_data=NULL; uint32_t overflow_size=0;
    assert(fs->ops->snapshot(&node,&overflow_data,&overflow_size)<0);
    assert(!overflow_data && !overflow_size);
    registered->name="procfs";
    assert(fs->ops->lookup(&root,"input",&node));
    check_snapshot(&node,"USBController: running\nUHCI: 3\nOHCI: 0\nEHCI: 0\nxHCI: 1\n"
                         "USBKeyboards: 2\nUSBMice: 1\nPS2Initialized: 1\nPS2Scancodes: 4294967295\n"
                         "USBScancodes: 30\nUSBPCI: 0xA2AF8086\nUSBMMIO: 0x00000000F7210000\n"
                         "CountScope: USB HID interfaces; PS/2 readiness is separate\n");
    assert(fs->ops->lookup(&root,"meminfo",&node));
    check_snapshot(&node,"MemTotal: 64 kB\nMemFree: 32 kB\nMemUsed: 32 kB\n"
                         "HeapTotal: 512 kB\nHeapFree: 488 kB\nManagedLimit: 131072 kB\n"
                         "Scope: allocatable page pool; excludes reserved RAM\n");
    assert(fs->ops->lookup(&root,"uptime",&node));
    check_snapshot(&node,"0.00\n"); procfs_tick(999); check_snapshot(&node,"0.99\n");
    procfs_tick(1); check_snapshot(&node,"1.00\n");
    procfs_tick(UINT32_MAX); check_snapshot(&node,"4294968.29\n");
    allocation_failure=1; uint8_t *data=NULL; uint32_t size=0;
    assert(fs->ops->snapshot(&node,&data,&size)<0 && !data && !size);
    assert(allocations == frees && polls);
    puts("procfs host slice/snapshot/EOF/overflow/uptime/allocation tests passed");
}

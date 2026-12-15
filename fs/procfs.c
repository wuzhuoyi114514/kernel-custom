/* Small read-only system-information filesystem. Render directly into a
 * requested byte range so readers can use arbitrarily small buffers without
 * putting complete reports on the 4 KiB kernel stack. */
#include "procfs.h"
#include "vfs.h"
#include "mount.h"
#include "memory.h"
#include "string.h"
#include "keyboard.h"
#include "net.h"
#include "usb.h"
#include "tty.h"
#include "../src/kernel/task.h"

enum { PROC_ROOT, PROC_VERSION, PROC_UPTIME, PROC_MEMINFO, PROC_MOUNTS,
       PROC_TASKS, PROC_INPUT, PROC_NET };
static const char *const names[] = {
    "version", "uptime", "meminfo", "mounts", "tasks", "input", "net"
};
static volatile uint32_t uptime_seconds, uptime_ms;

/* The syscall gate masks the PIT while reading this pair. */
void procfs_uptime(uint32_t *seconds, uint32_t *nanoseconds) {
    *seconds = uptime_seconds;
    *nanoseconds = uptime_ms * 1000000u;
}

void procfs_tick(uint32_t elapsed_ms) {
    uptime_seconds += elapsed_ms / 1000u;
    uint32_t remainder = uptime_ms + elapsed_ms % 1000u;
    if (remainder >= 1000u) {
        uptime_seconds++;
        remainder -= 1000u;
    }
    uptime_ms = remainder;
}

struct report {
    uint32_t offset, capacity, position, copied;
    uint8_t *buffer;
};

static void emit(struct report *out, const char *text) {
    for (; *text; text++, out->position++)
        if (out->position >= out->offset && out->copied < out->capacity)
            out->buffer[out->copied++] = (uint8_t)*text;
}

static void number(struct report *out, uint32_t value) {
    char digits[11];
    unsigned count = 0;
    do {
        digits[count++] = '0' + value % 10u;
        value /= 10u;
    } while (value);
    while (count) {
        char one[2] = { digits[--count], 0 };
        emit(out, one);
    }
}

static void hex(struct report *out, uint32_t value) {
    static const char digits[] = "0123456789ABCDEF";
    char text[9];
    for (unsigned i = 0; i < 8; i++)
        text[i] = digits[(value >> (28u - 4u * i)) & 15u];
    text[8] = 0;
    emit(out, text);
}

static void field(struct report *out, const char *name, uint32_t value,
                  const char *suffix) {
    emit(out, name);
    number(out, value);
    emit(out, suffix);
}

static void ipv4(struct report *out, const char *label, uint32_t ip) {
    emit(out, label);
    for (int shift = 24; shift >= 0; shift -= 8) {
        number(out, (ip >> shift) & 255);
        emit(out, shift ? "." : "\n");
    }
}

static const char *state_name(task_state_t state) {
    switch (state) {
    case TASK_READY: return "ready";
    case TASK_RUNNING: return "running";
    case TASK_WAITING: return "waiting";
    case TASK_UNINTERRUPTIBLE: return "blocked";
    case TASK_INIT_WAIT: return "sleep";
    case TASK_ZOMBIE: return "zombie";
    default: return "unused";
    }
}

static void mount_field(struct report *out, const char *text) {
    for (; *text; text++) {
        switch (*text) {
        case ' ': emit(out, "\\040"); break;
        case '\t': emit(out, "\\011"); break;
        case '\n': emit(out, "\\012"); break;
        case '\\': emit(out, "\\134"); break;
        default: {
            char one[2] = { *text, 0 };
            emit(out, one);
        }
        }
    }
}

static void render(uint32_t id, struct report *out) {
    switch (id) {
    case PROC_VERSION:
        emit(out, "AkaOS 0.1 i386\n");
        break;
    case PROC_UPTIME: {
        /* Both words are updated by IRQ0. This reader is reached through
         * the syscall gate with interrupts disabled, so the pair is coherent. */
        uint32_t seconds = uptime_seconds, fraction = uptime_ms / 10u;
        number(out, seconds);
        emit(out, ".");
        if (fraction < 10u) emit(out, "0");
        number(out, fraction);
        emit(out, "\n");
        break;
    }
    case PROC_MEMINFO: {
        struct memory_stats stats;
        memory_get_stats(&stats);
        field(out, "MemTotal: ", stats.total_bytes / 1024u, " kB\n");
        field(out, "MemFree: ", stats.free_bytes / 1024u, " kB\n");
        field(out, "MemUsed: ", (stats.total_bytes - stats.free_bytes) / 1024u, " kB\n");
        field(out, "HeapTotal: ", stats.heap_total_bytes / 1024u, " kB\n");
        field(out, "HeapFree: ", stats.heap_free_bytes / 1024u, " kB\n");
        field(out, "ManagedLimit: ", stats.managed_limit_bytes / 1024u, " kB\n");
        emit(out, "Scope: allocatable page pool; excludes reserved RAM\n");
        break;
    }
    case PROC_MOUNTS:
        for (uint32_t i = 0; i < vfs_mount_count(); i++) {
            const mount_entry_t *mount = vfs_mount_get(i);
            if (!mount || !mount->used) continue;
            mount_field(out, *mount->source ? mount->source : "none");
            emit(out, " ");
            mount_field(out, mount->mountpoint);
            emit(out, " ");
            mount_field(out, mount->type->name);
            emit(out, (mount->flags & MS_RDONLY) ? " ro" : " rw");
            if (mount->flags & MS_NOEXEC) emit(out, ",noexec");
            emit(out, " 0 0\n");
        }
        break;
    case PROC_TASKS:
        emit(out, "PID PPID STATE NAME\n");
        for (uint32_t i = 0; i < MAX_TASKS; i++) {
            const task_t *task = &tasks[i];
            if (task->state == TASK_UNUSED) continue;
            number(out, task->pid);
            emit(out, " ");
            number(out, task->parent_pid);
            emit(out, " ");
            emit(out, state_name(task->state));
            emit(out, " ");
            emit(out, task->name[0] ? task->name : "?");
            emit(out, "\n");
        }
        break;
    case PROC_NET: {
        emit(out, "lo: 127.0.0.1\neth0: ");
        emit(out, !net.enabled ? "disabled\n" : !net.present ? "unavailable\n" :
                  !net.link ? "e1000 link down\n" : !net.ip ? "e1000 DHCP pending\n" : "e1000 up\n");
        emit(out, "MAC: ");
        const char *digits = "0123456789abcdef";
        for (unsigned i = 0; i < 6; i++) {
            char octet[] = {digits[net.mac[i] >> 4], digits[net.mac[i] & 15], i == 5 ? '\n' : ':', 0};
            emit(out, octet);
        }
        ipv4(out, "IPv4: ", net.ip);
        ipv4(out, "Mask: ", net.mask);
        ipv4(out, "Gateway: ", net.gateway);
        ipv4(out, "DNS: ", net.dns);
        field(out, "RX: ", net.rx, "\n");
        field(out, "TX: ", net.tx, "\n");
        field(out, "Drops: ", net.drops, "\n");
        field(out, "TCPRetries: ", net.retries, "\n");
        break;
    }
    case PROC_INPUT: {
        /* Topology enumeration remains in process context; a status read
         * includes devices discovered after the initial boot snapshot. */
        usb_poll();
        struct usb_input_status usb;
        struct keyboard_status keyboard;
        usb_input_status(&usb);
        keyboard_get_status(&keyboard);
        emit(out, usb.running ? "USBController: running\n" : "USBController: unavailable\n");
        field(out, "UHCI: ", usb.uhci, "\n");
        field(out, "OHCI: ", usb.ohci, "\n");
        field(out, "EHCI: ", usb.ehci, "\n");
        field(out, "xHCI: ", usb.xhci, "\n");
        field(out, "USBKeyboards: ", usb.keyboards, "\n");
        field(out, "USBMice: ", usb.mice, "\n");
        field(out, "PS2Initialized: ", keyboard.ps2_initialized, "\n");
        field(out, "PS2Scancodes: ", keyboard.ps2_scancodes, "\n");
        field(out, "USBScancodes: ", keyboard.usb_scancodes, "\n");
        if (usb.error) {
            emit(out, "USBError: "); emit(out, usb.error); emit(out, "\n");
            emit(out, "USBDetail: 0x"); hex(out, usb.error_detail); emit(out, "\n");
        }
        emit(out, "USBPCI: 0x"); hex(out, usb.pci_id); emit(out, "\n");
        emit(out, "USBMMIO: 0x"); hex(out, usb.mmio_high); hex(out, usb.mmio_low); emit(out, "\n");
        emit(out, "CountScope: USB HID interfaces; PS/2 readiness is separate\n");
        break;
    }
    default: break;
    }
}

static bool procfs_lookup(vfs_node_t *parent, const char *name, vfs_node_t *out) {
    if (!parent || parent->type != VFS_TYPE_DIR) return false;
    if (!strcmp(name, ".") || !strcmp(name, "..")) { *out = *parent; return true; }
    for (uint32_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(name, names[i])) continue;
        memset(out, 0, sizeof(*out));
        out->fs = parent->fs;
        out->internal_id = i + 1u;
        out->type = VFS_TYPE_FILE;
        out->mode = 0100444;
        strncpy(out->name, name, VFS_NAME_MAX);
        /* Virtual files have size 0; their read operation determines EOF. */
        return true;
    }
    return false;
}

static int procfs_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    if (!node || node->type != VFS_TYPE_FILE || node->internal_id < PROC_VERSION ||
        node->internal_id > PROC_NET || (!buffer && size)) return -1;
    if (!size) return 0;
    struct report out = { offset, size, 0, 0, buffer };
    render(node->internal_id, &out);
    return (int)out.copied;
}

static int procfs_snapshot(vfs_node_t *node, uint8_t **data, uint32_t *size) {
    if (!node || !data || !size || node->type != VFS_TYPE_FILE ||
        node->internal_id < PROC_VERSION || node->internal_id > PROC_NET) return -1;
    /* This bound exceeds the maximum task/mount reports. Fail closed if a
     * later extension grows a report beyond it, rather than truncate EOF. */
    const uint32_t capacity = 8192u;
    uint8_t *buffer = kmalloc(capacity);
    if (!buffer) return -1;
    struct report out = { 0, capacity, 0, 0, buffer };
    render(node->internal_id, &out);
    if (out.position > capacity) {
        kfree(buffer);
        return -1;
    }
    *data = buffer;
    *size = out.position;
    return 0;
}

static bool procfs_readdir(vfs_node_t *node, uint32_t *cookie, struct dirent *out) {
    if (!node || node->internal_id != PROC_ROOT || !cookie || !out ||
        *cookie >= sizeof(names) / sizeof(names[0])) return false;
    uint32_t index = *cookie;
    memset(out, 0, sizeof(*out));
    out->d_ino = index + 1u;
    out->d_off = index + 1u;
    out->d_type = 8; /* DT_REG */
    strcpy(out->d_name, names[index]);
    out->d_reclen = sizeof(struct dirent) - sizeof(out->d_name) + strlen(out->d_name) + 1u;
    *cookie = index + 1u;
    return true;
}

static bool procfs_ls(vfs_node_t *node) {
    if (!node || node->internal_id != PROC_ROOT) return false;
    for (uint32_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        tty_write(names[i], strlen(names[i]));
        tty_write("\n", 1);
    }
    return true;
}

static vfs_filesystem_ops_t procfs_ops = {
    .lookup = procfs_lookup, .read = procfs_read,
    .ls = procfs_ls, .readdir = procfs_readdir,
    .snapshot = procfs_snapshot
};
static vfs_filesystem_t procfs = { "procfs", &procfs_ops, NULL };

static bool procfs_mount(vfs_fs_type_t *self, const char *dev, uint32_t flags,
                         vfs_filesystem_t **out_fs, vfs_node_t *root) {
    (void)self; (void)dev; (void)flags;
    memset(root, 0, sizeof(*root));
    root->fs = &procfs;
    root->type = VFS_TYPE_DIR;
    root->mode = 0040555;
    strcpy(root->name, "proc");
    *out_fs = &procfs;
    return true;
}

void procfs_register(void) {
    static vfs_fs_type_t type = { "procfs", procfs_mount, NULL };
    vfs_register_fs_type(&type);
}

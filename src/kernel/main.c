/*
 * src/kernel/main.c — AkaOS kernel entry point and core logic.
 *
 * This file contains:
 *   - kmain(): kernel initialization (GDT, IDT, memory, VFS, framebuffer, etc.)
 *   - c_syscall_handler(): interrupt 0x80 dispatcher for user-mode syscalls
 *   - shell_loop()/handle_command(): kernel interactive shell
 *   - run_user_program_from_file(): ELF loader and task launcher
 *
 * Syscall convention: eax=syscall_number, ebx/ecx/edx/esi/edi=args 1-5.
 * Kernel load address: 0x00100000 (1 MiB). User program base: 0x00800000.
 */
#include <stdint.h>
#include <stddef.h>
#include "ext2.h"
#include "ata.h"
#include "auto_user.h"
#include "disk.h"
#include "debug.h"
#include "keyboard.h"
#include "idt.h"
#include "vga.h"
#include "path.h"
#include "memory.h"
#include "fb.h"
#include "fbcon.h"
#include "string.h"
#include "fs_runtime.h"
#include "shell_state.h"
#include "io.h"
#include "panic.h"
#include "gdt.h"
#include "shell_api.h"
#include "syscall.h"
#include <initqueue.h>
int native_init_active;
static unsigned init_clock;
#include "vfs.h"
#include "fd.h"
#include "mount.h"
#include "task.h"
#include "tty.h"
#include "window.h"
#include "mouse.h"
#include "dmesg.h"
#include "console.h"
#include "usb.h"
#include "apic.h"
#include "acpi.h"
#include "errno.h"
#include "procfs.h"
#include "net.h"
#include <sys/socket.h>

#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_CODE   0x1B  // 0x18 | 3
#define GDT_USER_DATA   0x23  // 0x20 | 3
#define GDT_TSS         0x28  // TSS 的选择子
#define SHELL_BUF_SIZE 256
#define MAX_HISTORY 30  // 最多保存 30 条历史记录

char g_init_path[128] = "/sbin/init";
static bool network_dhcp;
static int requested_drive = -1;

/* UEFI GOP memory is directly addressable before the kernel enables paging.
 * Start the text console here so a machine without a serial port can show
 * where boot stops. The framebuffer must fit in the kernel's 32-bit address
 * space; high GOP addresses continue through the existing fallback path. */
static int init_early_gop_console(uint32_t mb_info_addr) {
    if (mb_info_addr == 0) return 0;

    struct multiboot_info *mb = (struct multiboot_info *)mb_info_addr;
    if (!(mb->flags & (1u << 12)) || mb->framebuffer_type != 1 ||
        mb->framebuffer_bpp != 32 || mb->framebuffer_addr == 0 ||
        mb->framebuffer_addr >= 0x100000000ULL) {
        return 0;
    }

    uint64_t size = (uint64_t)mb->framebuffer_pitch * mb->framebuffer_height;
    uint64_t end = mb->framebuffer_addr + size;
    if (mb->framebuffer_width == 0 || mb->framebuffer_height == 0 ||
        mb->framebuffer_width > 8192 || mb->framebuffer_height > 8192 ||
        mb->framebuffer_pitch < mb->framebuffer_width * 4u ||
        size == 0 || size > 256u * 1024u * 1024u ||
        end < mb->framebuffer_addr || end > 0x100000000ULL) {
        return 0;
    }

    fb_set_rgb_order(mb->framebuffer_red_field_position == 0 &&
                     mb->framebuffer_blue_field_position == 16);
    fb_init(mb->framebuffer_addr, mb->framebuffer_width,
            mb->framebuffer_height, mb->framebuffer_pitch,
            mb->framebuffer_bpp);
    fbcon_init();
    clear_screen();
    return 1;
}

static void parse_init_cmdline(uint32_t mb_info_addr) {
    if (!mb_info_addr) return;
    struct multiboot_info *mb = (struct multiboot_info *)mb_info_addr;
    if (!(mb->flags & (1 << 2)) || mb->cmdline == 0) return;
    const char *cmdline = (const char *)mb->cmdline;
    const char *prefix = "init=";
    for (const char *p = cmdline; *p; p++) {
        int match = 1;
        for (int i = 0; prefix[i]; i++) {
            if (p[i] != prefix[i]) { match = 0; break; }
        }
        if (match && (p == cmdline || p[-1] == ' ' || p[-1] == '\t')) {
            const char *val = p + 5;
            int i = 0;
            while (val[i] && val[i] != ' ' && val[i] != '\t' &&
                   val[i] != '\r' && val[i] != '\n' && i < 127) {
                g_init_path[i] = val[i];
                i++;
            }
            g_init_path[i] = '\0';
            break;
        }
    }
    /* boot_silent / quiet: keep the log in the ring buffer but never
     * echo it to the screen, even during the boot phase. */
    for (const char *p = cmdline; *p; p++) {
        int at_start = (p == cmdline || p[-1] == ' ' || p[-1] == '\t');
        if (at_start && !strncmp(p, "root=/dev/sd", 12) && (p[12] == 'a' || p[12] == 'b') &&
            (!p[13] || p[13] == ' ' || p[13] == '\t' || p[13] == '\r' || p[13] == '\n'))
            requested_drive = p[12] - 'a';
        if (at_start && !strncmp(p, "net=dhcp", 8) &&
            (!p[8] || p[8] == ' ' || p[8] == '\t' || p[8] == '\r' || p[8] == '\n'))
            network_dhcp = true;
        if (at_start && strncmp(p, "boot_silent", 11) == 0 &&
            (p[11] == '\0' || p[11] == ' ')) {
            console_set_boot_silent(1);
        }
        if (at_start && strncmp(p, "quiet", 5) == 0 &&
            (p[5] == '\0' || p[5] == ' ')) {
            console_set_boot_silent(1);
        }
    }
}

static char g_history[MAX_HISTORY][SHELL_BUF_SIZE];
static int g_history_count = 0;
static int g_history_idx = -1;
uint32_t g_cwd_inode = 2;
struct ext2_group_desc *fs_gdt = 0;
struct ext2_superblock *g_sb = 0;



struct gdt_entry {
  uint16_t limit_low;
  uint16_t base_low;
  uint8_t  base_middle;
  uint8_t  access;
  uint8_t  granularity;
  uint8_t  base_high;
} __attribute__((packed));

struct gdt_ptr {
  uint16_t limit;
  uint32_t base;
} __attribute__((packed));

struct gdt_entry gdt[7];
struct gdt_ptr gp;
struct tss_entry tss;
uint32_t g_user_kernel_esp = 0;
uint32_t g_mb_info_addr = 0;

char g_cwd_path[128] = "/";

static void gdt_set_gate(int num, uint32_t base, uint32_t limit,
    uint8_t access, uint8_t gran)
{
  gdt[num].base_low    = base & 0xFFFF;
  gdt[num].base_middle = (base >> 16) & 0xFF;
  gdt[num].base_high   = (base >> 24) & 0xFF;

  gdt[num].limit_low   = limit & 0xFFFF;
  gdt[num].granularity = (limit >> 16) & 0x0F;

  gdt[num].granularity |= gran & 0xF0;
  gdt[num].access      = access;
}

void gdt_set_tls(uint32_t base) {
  gdt_set_gate(6, base, 0xfffff, 0xf2, 0xcf);
}

void tss_init(uint32_t ss0, uint32_t esp0) {
  uint32_t base = (uint32_t)&tss;
  uint32_t limit = sizeof(tss) - 1;

  for(uint32_t i = 0; i < sizeof(tss); i++) ((char*)&tss)[i] = 0;

  tss.ss0 = ss0;
  tss.esp0 = esp0;
  tss.iomap_base = sizeof(tss);

  gdt_set_gate(5, base, limit, 0x89, 0x00);
}

void gdt_init()
{
  gp.limit = sizeof(gdt) - 1;
  gp.base  = (uint32_t)&gdt;

  gdt_set_gate(0, 0, 0, 0, 0);                // Null
  gdt_set_gate(1, 0, 0xFFFFFFFF, 0x9A, 0xCF); // Kernel Code (Ring 0)
  gdt_set_gate(2, 0, 0xFFFFFFFF, 0x92, 0xCF); // Kernel Data (Ring 0)

  gdt_set_gate(3, 0, 0xFFFFFFFF, 0xFA, 0xCF); // User Code (Ring 3)
  gdt_set_gate(4, 0, 0xFFFFFFFF, 0xF2, 0xCF); // User Data (Ring 3)

  tss_init(GDT_KERNEL_DATA, 0x90000);
  gdt_flush((uint32_t)&gp);
  __asm__ __volatile__("movw $0x28, %ax; ltr %ax");
}

#define VGA_ADDRESS 0xB8000

/* Forward declarations for refactored shell helpers */
static void shell_emit_prompt(void);
static void shell_history_add(const char *line);
static void shell_handle_history_up(char *buf, int *pos, int *len);
static void shell_handle_history_down(char *buf, int *pos, int *len);
static void shell_handle_backspace(char *buf, int *pos, int *len);
static void shell_insert_char(char *buf, int c, int *pos, int *len);
static void emit_prog_loop(uint8_t *prog, uint8_t *msg);

void handle_command(char *cmd);
void shell_backspace(int *pos);
void shell_loop(void);
extern void user_exit_return_stub(void);
static const char *user_msg = "Hello from Ring 3 Syscall!\n";

uint32_t generic_exception_handler(uint32_t vector, uint32_t esp) {
    uint32_t *stack = (uint32_t *)esp;
    uint32_t eip = stack[13];
    uint32_t error_code = stack[12];
    if ((stack[14] & 3) == 3 && vector != 8) {
        dbg_kv("task", "faulting instruction", eip);
        return task_fault(vector == 0 ? 8 : vector == 6 ? 4 : 11);
    }

    const char *names[] = {
        [0] = "#DE Divide Error", [6] = "#UD Invalid Opcode",
        [7] = "#NM Device Not Available", [8] = "#DF Double Fault",
        [10] = "#TS Invalid TSS", [11] = "#NP Segment Not Present",
        [12] = "#SS Stack-Segment Fault", [13] = "#GP General Protection Fault"
    };
    const char *name = vector < sizeof(names) / sizeof(names[0]) && names[vector] ?
                       names[vector] : "Unknown Exception";

    vga_set_color(COLOR_WHITE, COLOR_RED);
    vga_puts("\n!!! KERNEL EXCEPTION !!!\n");
    vga_puts("Exception: ");
    vga_puts(name);
    vga_puts("\nVector: ");
    print_hex(vector);
    vga_puts("\nEIP: ");
    print_hex(eip);
    vga_puts("\n");
    vga_reset_color();

    dbg_kv("exception", "vector", vector);
    dbg_kv("exception", "eip", eip);
    dbg_kv("exception", "error", error_code);

    __asm__ __volatile__("cli; hlt");
    while(1);
}

static int g_shell_needs_reset = 0;

void shell_reset(void)
{
    g_shell_needs_reset = 1;
}

/* The syscall gate masks IRQs already. The kernel shell enters with IF set.
 * Keep the last cache write and the power request together on this CPU. */
static int system_power(uint32_t action)
{
    if (action != POWER_OFF && action != POWER_REBOOT) return -EINVAL;
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    int result = -EIO;
    if (!buffer_sync()) {
        dbg_warn("power", "filesystem sync failed");
    } else {
        result = action == POWER_OFF ? acpi_shutdown() : acpi_reboot();
    }
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
    return result;
}

/*
 * c_syscall_handler — interrupt 0x80 dispatch table.
 *
 * Called from boot.s:syscall_handler_asm with syscall number in eax and
 * arguments in ebx/ecx/edx/esi/edi. Returns result in eax (or new ESP for
 * scheduling syscalls like SYS_EXIT, SYS_YIELD, SYS_EXEC).
 */
uint32_t c_syscall_handler(struct syscall_regs *regs) {
  task_reap_collected();
  uint32_t syscall_num = regs->eax;
  if (current_task && current_task->linux32.active) {
      syscall_num = linux_dispatch(regs);
      if (!syscall_num) return (uint32_t)regs;
  }

  switch (syscall_num) {
    case SYS_WM_INFO: {
        struct wm_info *info = (struct wm_info *)regs->ebx;
        regs->eax = -1;
        if (current_task && fb_is_ready() &&
            paging_user_buffer(current_task->page_directory, regs->ebx, sizeof(*info), true)) {
            info->width = fb_get_width();
            info->height = fb_get_height();
            memcpy(info->font, g_font, sizeof(info->font));
            regs->eax = 0;
        }
        break;
    }
    case SYS_WM_BLIT: {
        uint32_t width = regs->esi, height = regs->edi;
        regs->eax = -1;
        if (current_task && width && height && height <= 131072u / width &&
            paging_user_buffer(current_task->page_directory, regs->ebx, width * height * 4, false))
            regs->eax = wm_blit((const uint32_t *)regs->ebx, regs->ecx, regs->edx, width, height);
        break;
    }
    case SYS_WM_EVENT:
        regs->eax = -2;
        if (current_task && paging_user_buffer(current_task->page_directory, regs->ebx,
                                              sizeof(struct mouse_event), true))
            regs->eax = wm_event((struct mouse_event *)regs->ebx, regs->ecx != 0);
        break;
    case SYS_INITCTL: {
        if (!current_task) { regs->eax = -EACCES; break; }
        if (regs->ebx == INIT_POST) {
            if (!paging_user_buffer(current_task->page_directory, regs->ecx,
                                    sizeof(struct init_request), false)) { regs->eax=-EFAULT; break; }
            regs->eax = init_post((void *)regs->ecx);
            break;
        }
        if (current_task->pid != 1) { regs->eax = -EACCES; break; }
        regs->eax = 0;
        if (regs->ebx == INIT_REGISTER) { native_init_active = init_registered = 1; break; }
        if (regs->ebx == INIT_WAIT) {
            if (regs->ecx) {
                if (!paging_user_buffer(current_task->page_directory, regs->ecx,
                                        sizeof(struct init_request), true)) { regs->eax=-EFAULT; break; }
                if (init_take((void *)regs->ecx)) { regs->eax=1; break; }
            }
            current_task->init_deadline = init_clock + 10;
            current_task->state = TASK_INIT_WAIT;
            return do_schedule();
        }
        if (regs->ebx == INIT_TREE || regs->ebx == INIT_BROADCAST) {
            if (regs->edx != 9 && regs->edx != 15) { regs->eax=-EINVAL; break; }
            for (int i=0; i<MAX_TASKS; i++) {
                task_t *s = &tasks[i];
                if (s->state == TASK_UNUSED || s->state == TASK_ZOMBIE || s->pid == 1) continue;
                if (regs->ebx == INIT_TREE && s->init_owner != regs->ecx) continue;
                do_kill(s->pid, regs->edx);
            }
            break;
        }
        regs->eax = -EINVAL;
        break;
    }
    case SYS_POWER:
        /* No user IDs yet. Reserve power control for init. Orphans also
         * have a parent PID of zero, so test the task's own PID. */
        regs->eax = (!current_task || current_task->pid != 1) ?
                    (uint32_t)-EACCES : (uint32_t)system_power(regs->ebx);
        break;
    case SYS_WRITE: {
                int fd = (int)regs->ebx;
                const char *buf = (const char *)regs->ecx;
                uint32_t len = regs->edx;

                if (!current_task) {
                    /* No user task (kernel shell context): fall back to tty. */
                    if (fd == FD_STDOUT || fd == FD_STDERR) {
                        tty_write(buf, len);
                        regs->eax = len;
                    } else {
                        regs->eax = (uint32_t)-1;
                    }
                    break;
                }

                file_t *f = fd_get_file(current_task->fd_table, fd);
                if (!f) { regs->eax = (uint32_t)-1; break; }
                if ((f->flags & 3u) == O_RDONLY) { regs->eax = (uint32_t)-1; break; }
                if (f->inet) {
                    regs->eax = inet_io(f, (void *)buf, len, true);
                    break;
                }
                if (f->socket) {
                    regs->eax = local_socket_io(f->socket, (void *)buf, len, true);
                    break;
                }
                if (f->shared) { regs->eax = -EINVAL; break; }

                if (f->is_pipe) {
                    /* Fast path: data/space available. */
                    int n = pipe_write(f->pipe, (const uint8_t *)buf, len);
                    if (n != -1) { regs->eax = (uint32_t)n; break; }

                    /* Would block. EPIPE if the reader is gone. */
                    if (f->pipe->read_closed) { regs->eax = (uint32_t)-1; break; }

                    task_t *blk = current_task;
                    uint32_t sched = sleep_on(&f->pipe->write_wait,
                                             (uint32_t)pipe_write_cont);
                    if (sched) return sched;

                    /* Aborted (no runnable task): stay in this syscall. */
                    if (blk) blk->kernel_esp = (uint32_t)regs;
                    regs->eax = (uint32_t)-1;
                    break;
                }

                int written = fd_write_data(f, buf, len);
                regs->eax = written < 0 && current_task->linux32.active ? -EIO : written;
                break;
            }
    case SYS_TTY_MOVE:
        regs->eax = vga_move_cursor(regs->ebx, regs->ecx);
        break;
    case SYS_CLEAR: {
              clear_screen();
              regs->eax = 0;
              break;
            }
    case SYS_EXIT: {
                task_exit(regs->ebx);
                uint32_t new_esp = do_schedule();
                if (new_esp) return new_esp;

                paging_switch_directory(kernel_pd);
                shell_reset();
                __asm__ __volatile__("mov %0, %%esp" :: "r"(g_user_kernel_esp));
                __asm__ __volatile__("sti");
                shell_loop();
                __builtin_unreachable();
            }
    case SYS_YIELD: {
                if (current_task) {
                    current_task->kernel_esp = (uint32_t)regs;
                    current_task->state = TASK_READY;
                }
                uint32_t new_esp = do_schedule();
                if (new_esp) return new_esp;

                return (uint32_t)regs;
            }
case SYS_READ_RAW: {
        regs->eax = (uint32_t)(unsigned char)tty_read_raw();
        break;
      }
case SYS_READ: {
        int fd = (int)regs->ebx;
        char *buf = (char *)regs->ecx;
        uint32_t max_len = regs->edx;

        if (!current_task) {
            if (fd == FD_STDIN) {
                regs->eax = (uint32_t)tty_read(buf, max_len);
            } else {
                regs->eax = (uint32_t)-1;
            }
            break;
        }

        file_t *f = fd_get_file(current_task->fd_table, fd);
        if (!f) { regs->eax = (uint32_t)-1; break; }
        if ((f->flags & 3u) == O_WRONLY) { regs->eax = (uint32_t)-1; break; }
        if (!max_len) { regs->eax = 0; break; }
        if (f->inet) {
            regs->eax = inet_io(f, buf, max_len, false);
            break;
        }
        if (f->socket) {
            regs->eax = local_socket_io(f->socket, buf, max_len, false);
            break;
        }
        if (f->shared) { regs->eax = -EINVAL; break; }

        if (f->is_pipe) {
            /* Fast path: data/EOF available. */
            int n = pipe_read(f->pipe, (uint8_t *)buf, max_len);
            if (n != -1) { regs->eax = (uint32_t)n; break; }

            /* Would block (empty pipe, writer still open). */
            task_t *blk = current_task;
            uint32_t sched = sleep_on(&f->pipe->read_wait, (uint32_t)pipe_read_cont);
            if (sched) return sched;

            /* Aborted (no runnable task): stay in this syscall. */
            if (blk) blk->kernel_esp = (uint32_t)regs;
            regs->eax = (uint32_t)-1;
            break;
        }

        if (f->node.type == VFS_TYPE_CHAR) {
            regs->eax = (uint32_t)vfs_read(&f->node, 0, max_len, (uint8_t *)buf);
            break;
        }

        if (f->node.type != VFS_TYPE_FILE) {
            regs->eax = (uint32_t)-1;
            break;
        }

        /* The filesystem owns EOF: generated files such as /proc entries
         * report size zero, and cached sizes may be stale after a write. */
        int nread;
        if (f->snapshot) {
            uint32_t available = f->offset < f->node.size ? f->node.size - f->offset : 0;
            uint32_t count = max_len < available ? max_len : available;
            memcpy(buf, f->snapshot + (count ? f->offset : 0), count);
            nread = (int)count;
        } else {
            nread = vfs_read(&f->node, f->offset, max_len, (uint8_t *)buf);
        }
        if (nread < 0) {
            regs->eax = (uint32_t)-1;
            break;
        }
        f->offset += (uint32_t)nread;
        regs->eax = (uint32_t)nread;
        break;
      }
    case SYS_EXEC: {
                const char *filepath = (const char *)regs->ebx;
                if (!current_task || paging_user_strlen(current_task->page_directory, filepath, 4096) < 0) {
                    regs->eax = (uint32_t)-1;
                    break;
                }

                uint32_t inode_num = resolve_path(filepath);
                if (inode_num == 0) {
                    regs->eax = (uint32_t)-1;
                    break;
                }

                uint32_t *page_directory = paging_create_user_directory();
                if (page_directory == 0) {
                    dbg_msg("exec", "address space create failed");
                    regs->eax = (uint32_t)-1;
                    break;
                }

                struct elf_image image;
                if (!load_elf_program_from_inode(inode_num, page_directory, &image)) {
                    dbg_msg("exec", "elf load failed");
                    paging_destroy_user_directory(page_directory);
                    regs->eax = (uint32_t)-1;
                    break;
                }

                /* Save the shell's kernel stack so the scheduler can restore
                   it after the child exits. */
                current_task->kernel_esp = (uint32_t)regs;

                /* Create the child task. */
                if (task_create_elf(&image, page_directory, filepath) != 0) {
                    dbg_msg("exec", "task_create failed");
                    paging_destroy_user_directory(page_directory);
                    regs->eax = (uint32_t)-1;
                    break;
                }
                uint32_t child_pid = task_last_created_pid();
                task_set_name(child_pid, filepath);
                dbg_kv("exec", "child pid", child_pid);

                /* Block the shell until the child exits. */
                current_task->state = TASK_WAITING;
                current_task->waiting_for_pid = child_pid;

                /* Switch to the child. When the child calls sys_exit,
                   task_exit wakes us and sets regs->eax to the exit status. */
                uint32_t new_esp = do_schedule();
                if (new_esp) return new_esp;

                /* Fallback: no child was scheduled (should not happen). */
                regs->eax = (uint32_t)-1;
                break;
            }
case SYS_WM_CREATE: {
        dbg_kv("cr", "ebx", regs->ebx);
        struct wm_create_args *args = (struct wm_create_args *)regs->ebx;
        if (!wm_active()) {
            if (wm_init() != 0) {
                regs->eax = (uint32_t)-1;
                break;
            }
            wm_set_fb_mode(true);
        }
        int wid = wm_create(args->x, args->y, args->w, args->h, args->title);
        dbg_kv("wm", "create", wid);
        {
            /* Direct identity-map read vs page-table-derived read */
            uint32_t dv = *(uint32_t *)0x001CA6FC;
            dbg_kv("wh", "direct", dv);
            uint32_t *pd = current_task->page_directory;
            if (pd) {
                uint32_t p0 = page_get_phys(pd, 0x8016FC);
                dbg_kv("wh", "pgphys", p0);
                if (p0) {
                    uint32_t pv = *(uint32_t *)p0;
                    dbg_kv("wh", "pgval", pv);
                    *(uint32_t *)0x001CA6FC = 0xDEADBEEF;
                }
            }
        }
        regs->eax = (uint32_t)wid;
        break;
      }
case SYS_WM_DESTROY: {
        wm_destroy(regs->ebx);
        regs->eax = 0;
        break;
      }
case SYS_WM_FILL: {
        wm_fill(regs->ebx, regs->ecx);
        {   uint32_t *pd = current_task->page_directory;
            if (pd) { uint32_t p0 = page_get_phys(pd, 0x8016FC);
            if (p0 && *(uint32_t *)p0 != 0) dbg_kv("fill", "w0", *(uint32_t *)p0); }
        }
        regs->eax = 0;
        break;
      }
case SYS_WM_PUTS: {
        struct wm_puts_args *args = (struct wm_puts_args *)regs->ebx;
        wm_puts(args->win_id, args->x, args->y, args->text, args->fg, args->bg);
        {   uint32_t *pd = current_task->page_directory;
            if (pd) { uint32_t p0 = page_get_phys(pd, 0x8016FC);
            if (p0 && *(uint32_t *)p0 != 0) dbg_kv("puts", "w0", *(uint32_t *)p0); }
        }
        regs->eax = 0;
        break;
      }
case SYS_WM_RECT: {
        struct wm_rect_args *args = (struct wm_rect_args *)regs->ebx;
        wm_rect(args->win_id, args->x, args->y, args->w, args->h, args->color);
        {   uint32_t *pd = current_task->page_directory;
            if (pd) { uint32_t p0 = page_get_phys(pd, 0x8016FC);
            if (p0 && *(uint32_t *)p0 != 0) dbg_kv("rect", "w0", *(uint32_t *)p0); }
        }
        regs->eax = 0;
        break;
      }
case SYS_WM_REFRESH: {
        struct mouse_event mev;
        while (mouse_event_pop(&mev) == 0)
            wm_handle_mouse(&mev);
        wm_composite();
        {   uint32_t *pd = current_task->page_directory;
            if (pd) { uint32_t p0 = page_get_phys(pd, 0x8016FC);
            if (p0 && *(uint32_t *)p0 != 0) dbg_kv("refr", "w0", *(uint32_t *)p0); }
        }
        regs->eax = 0;
        break;
      }
case SYS_WM_READKEY: {
        dbg_kv("rk", "ebx", regs->ebx);
        int k = wm_read_key(regs->ebx);
        dbg_kv("rk", "ret", (uint32_t)k);
        regs->eax = (uint32_t)k;
        break;
      }
case SYS_MOUSE_READ: {
        struct mouse_event *ev = (struct mouse_event *)regs->ebx;
        regs->eax = (uint32_t)mouse_event_pop(ev);
        break;
      }
      case SYS_OPEN: {
        const char *pathname = (const char *)regs->ebx;
        uint32_t flags = regs->ecx;
        regs->eax = (uint32_t)do_open(pathname, flags);
        break;
      }
      case SYS_CLOSE: {
        int fd = (int)regs->ebx;
        regs->eax = (uint32_t)do_close(fd);
        break;
      }
      case SYS_TTY_INTERRUPT:
        regs->eax = keyboard_take_interrupt();
        break;
      case SYS_ISATTY: {
        file_t *file = current_task ? fd_get_file(current_task->fd_table, (int)regs->ebx) : NULL;
        regs->eax = file && !file->is_pipe && file->node.type == VFS_TYPE_CHAR &&
                    !strcmp(file->node.name, "tty");
        break;
      }
      case SYS_GETDENTS: {
        int fd = (int)regs->ebx;
        struct dirent *dirp = (struct dirent *)regs->ecx;
        uint32_t count = regs->edx;
        regs->eax = (uint32_t)do_getdents(fd, dirp, count);
        break;
      }
      case SYS_STAT: {
        const char *pathname = (const char *)regs->ebx;
        struct stat *statbuf = (struct stat *)regs->ecx;
        regs->eax = (uint32_t)do_stat(pathname, statbuf);
        break;
      }
      case SYS_LSEEK: {
        int fd = (int)regs->ebx;
        uint32_t offset = regs->ecx;
        int whence = (int)regs->edx;
        regs->eax = (uint32_t)do_lseek(fd, offset, whence);
        break;
      }
      case SYS_GETPPID: {
        regs->eax = (uint32_t)do_getppid();
        break;
      }
      case SYS_GETPID: {
        regs->eax = (uint32_t)do_getpid();
        break;
      }
      case SYS_GETCWD: {
        char *buf = (char *)regs->ebx;
        uint32_t size = regs->ecx;
        regs->eax = (uint32_t)do_getcwd(buf, size);
        break;
      }
      case SYS_CHDIR: {
        const char *path = (const char *)regs->ebx;
        regs->eax = (uint32_t)do_chdir(path);
        break;
      }
      case SYS_DUP2: {
        int oldfd = (int)regs->ebx;
        int newfd = (int)regs->ecx;
        regs->eax = (uint32_t)do_dup2(oldfd, newfd);
        break;
      }
      case SYS_BRK: {
        void *brk = (void *)regs->ebx;
        regs->eax = (uint32_t)do_brk(brk);
        break;
      }
      case SYS_PIPE: {
        int *pipefd = (int *)regs->ebx;
        regs->eax = (uint32_t)do_pipe(pipefd);
        break;
      }
      case SYS_ACCESS: {
        const char *pathname = (const char *)regs->ebx;
        int mode = (int)regs->ecx;
        regs->eax = (uint32_t)do_access(pathname, mode);
        break;
      }
      case SYS_SYNC:
        regs->eax = buffer_sync() ? 0 : -EIO;
        break;
      case SYS_UNLINK:
      case SYS_RMDIR:
      case SYS_RENAME:
      case SYS_TOUCH: {
        const char *path = (const char *)regs->ebx;
        const char *dest = (const char *)regs->ecx;
        if (!current_task || paging_user_strlen(current_task->page_directory, path, 4096) < 0 ||
            (syscall_num == SYS_RENAME && paging_user_strlen(current_task->page_directory, dest, 4096) < 0))
            regs->eax = -EFAULT;
        else if (syscall_num == SYS_RENAME) regs->eax = do_rename(path, dest);
        else if (syscall_num == SYS_TOUCH) regs->eax = do_touch(path, regs->ecx != 0);
        else regs->eax = do_remove(path, syscall_num == SYS_RMDIR);
        break;
      }
      case SYS_MKDIR: {
        const char *path = (const char *)regs->ebx;
        regs->eax = (uint32_t)do_mkdir(path);
        break;
      }
      case SYS_KILL: {
        int pid = (int)regs->ebx;
        int sig = (int)regs->ecx;
        regs->eax = (uint32_t)do_kill(pid, sig);
        if (current_task && current_task->state == TASK_ZOMBIE) {
            /* We killed ourselves: switch away. */
            uint32_t new_esp = do_schedule();
            if (new_esp) return new_esp;
            paging_switch_directory(kernel_pd);
            shell_reset();
            __asm__ __volatile__("mov %0, %%esp" :: "r"(g_user_kernel_esp));
            __asm__ __volatile__("sti");
            shell_loop();
            __builtin_unreachable();
        }
        break;
      }
      case SYS_SIGNAL: {
        int signum = (int)regs->ebx;
        void *handler = (void *)regs->ecx;
        regs->eax = (uint32_t)do_signal(signum, handler);
        break;
      }
      case SYS_FB_GET: {
        uint32_t *args = (uint32_t *)regs->ebx;
        regs->eax = (uint32_t)do_fb_get((uint32_t *)args[0], (uint32_t *)args[1], (uint32_t *)args[2]);
        break;
      }
      case SYS_SOCKET: case SYS_BIND: case SYS_LISTEN: case SYS_ACCEPT: case SYS_CONNECT: {
        static const unsigned ops[] = {SC_SOCKET, SC_BIND, SC_LISTEN, SC_ACCEPT, SC_CONNECT};
        uint32_t a[6] = {regs->ebx, regs->ecx, regs->edx};
        regs->eax = socket_call(ops[syscall_num - SYS_SOCKET], a);
        break;
      }
      case SYS_SOCKETCALL:
        regs->eax = socket_call_user(regs->ebx, regs->ecx);
        break;
      case SYS_SEND_FD:
        regs->eax = do_send_fd(regs->ebx, regs->ecx);
        break;
      case SYS_RECV_FD:
        regs->eax = do_recv_fd(regs->ebx);
        break;
      case SYS_MEMFD_CREATE:
        regs->eax = do_memfd_create(regs->ebx);
        break;
      case SYS_MMAP: {
        struct mmap_args *args = (struct mmap_args *)regs->ebx;
        regs->eax = -1;
        if (current_task && paging_user_buffer(current_task->page_directory, regs->ebx, sizeof(*args), false))
            regs->eax = (uint32_t)do_mmap(args->addr, args->length, args->prot, args->flags,
                                          args->fd, args->offset);
        break;
      }
      case SYS_MUNMAP: {
        void *addr = (void *)regs->ebx;
        uint32_t length = regs->ecx;
        regs->eax = (uint32_t)do_munmap(addr, length);
        break;
      }
      case SYS_CLOCK_GETTIME: {
        int clk_id = (int)regs->ebx;
        struct timespec *tp = (struct timespec *)regs->ecx;
        regs->eax = (uint32_t)do_clock_gettime(clk_id, tp);
        break;
      }
      case SYS_NANOSLEEP: {
        const struct timespec *req = (const struct timespec *)regs->ebx;
        struct timespec *rem = (struct timespec *)regs->ecx;
        regs->eax = (uint32_t)do_nanosleep(req, rem);
        break;
      }
      case SYS_WAITPID: {
        int pid = (int)regs->ebx;
        int *status = (int *)regs->ecx;
        int options = (int)regs->edx;
        task_t *me = current_task;
        uint32_t ret = (uint32_t)do_waitpid(pid, status, options, regs);
        if (me && me->state == TASK_WAITING) {
            /* Blocked: ret is the new kernel esp to switch to. */
            return ret;
        }
        regs->eax = ret;
        break;
      }
      case SYS_FORK: {
        regs->eax = (uint32_t)do_fork(regs);
        break;
      }
      case SYS_EXECVE: {
        const char *path = (const char *)regs->ebx;
        char *const *argv = (char *const *)regs->ecx;
        char *const *envp = (char *const *)regs->edx;
        bool linux_caller = current_task && current_task->linux32.active;
        int result = do_execve(path, argv, envp, regs);
        regs->eax = !linux_caller && result < 0 ? -1 : result;
        break;
      }
      case SYS_SIGRETURN: {
        if (current_task && current_task->signal_delivering) {
            struct syscall_regs *saved = &current_task->signal_saved;
            /* Restore the frame interrupted by the signal. */
            uint32_t saved_eax = saved->eax;
            *regs = *saved;
            regs->eax = saved_eax;
            current_task->signal_delivering = false;
        }
        regs->eax = 0;
        break;
      }
    default:
            dbg_kv("syscall", "unknown", syscall_num);
            regs->eax = (uint32_t)-1;
            break;
  }
  return (uint32_t)regs;
}

uint32_t timer_c_handler(uint32_t esp)
{
    init_clock++;
    for (int i=0; i<MAX_TASKS; i++)
        if (tasks[i].state == TASK_INIT_WAIT &&
            (int)(init_clock-tasks[i].init_deadline) >= 0) tasks[i].state=TASK_READY;
    usb_tick(10); /* PIT channel 0 runs at 100 Hz. */
    procfs_tick(10);
    net_tick();
    serial_poll();
    if (!current_task) return esp;
    current_task->kernel_esp = esp;
    current_task->state = TASK_READY;

    uint32_t new_esp = do_schedule();
    if (new_esp) return new_esp;

    /* No task to switch to - return same ESP */
    return esp;
}

void print_hex(uint32_t val) {
  char buf[11];

  buf[0] = '0';
  buf[1] = 'x';
  buf[10] = '\0';

  const char *lookup = "0123456789ABCDEF";

  for (int i = 9; i >= 2; i--) {
    buf[i] = lookup[val & 0x0F];
    val >>= 4;
  }

  serial_puts(buf);
}

void shell_backspace(int *pos)
{
  if (*pos <= 0) return;

  (*pos)--;

  serial_puts("\b \b");
}

void run_shell()
{
  vga_set_color(COLOR_YELLOW, COLOR_BLACK);
  vga_puts("Welcome to Kernel Shell \n");

  vga_set_color(COLOR_GREEN, COLOR_BLACK);
  vga_puts("Kernel:");
  vga_set_color(COLOR_LIGHT_CYAN, COLOR_BLACK);
  vga_puts("/");
  vga_set_color(COLOR_WHITE, COLOR_BLACK);
  vga_puts("> ");

  shell_loop();
}

/* Print the kernel shell prompt: "Kernel:<cwd>-> " */
static void shell_emit_prompt(void)
{
    vga_set_color(COLOR_GREEN, COLOR_BLACK);
    vga_puts("Kernel:");
    vga_set_color(COLOR_LIGHT_CYAN, COLOR_BLACK);
    vga_puts(g_cwd_path);
    vga_set_color(COLOR_WHITE, COLOR_BLACK);
    vga_puts("> ");
}

/* Append a line to the command history ring buffer. */
static void shell_history_add(const char *line)
{
    if (g_history_count == 0 ||
        strcmp(g_history[(g_history_count - 1) % MAX_HISTORY], line) != 0) {
        if (g_history_count < MAX_HISTORY) {
            strcpy(g_history[g_history_count], line);
            g_history_count++;
        } else {
            for (int i = 1; i < MAX_HISTORY; i++) {
                strcpy(g_history[i - 1], g_history[i]);
            }
            strcpy(g_history[MAX_HISTORY - 1], line);
        }
    }
}

/* Erase the whole input, including text to the right of the cursor. */
static void shell_erase_input(int pos, int len)
{
    for (int i = 0; i < pos; i++) vga_putc(0x7F);
    for (int i = 0; i < len; i++) vga_putc(' ');
    for (int i = 0; i < len; i++) vga_putc(0x7F);
}

/* Navigate up through command history (Up / 0x11). */
static void shell_handle_history_up(char *buf, int *pos, int *len)
{
    if (g_history_count == 0 || g_history_idx <= 0) return;
    g_history_idx--;
    shell_erase_input(*pos, *len);
    strcpy(buf, g_history[g_history_idx]);
    *pos = *len = strlen(buf);
    vga_puts(buf);
}

/* Navigate down through command history (Down / 0x12). */
static void shell_handle_history_down(char *buf, int *pos, int *len)
{
    if (g_history_idx >= g_history_count) return;
    g_history_idx++;
    shell_erase_input(*pos, *len);
    if (g_history_idx == g_history_count) {
        buf[0] = '\0';
        *pos = *len = 0;
    } else {
        strcpy(buf, g_history[g_history_idx]);
        *pos = *len = strlen(buf);
        vga_puts(buf);
    }
}

/* Remove the character before the cursor without erasing the redrawn tail. */
static void shell_handle_backspace(char *buf, int *pos, int *len)
{
    if (*pos <= 0) return;
    (*pos)--;
    for (int i = *pos; i < *len - 1; i++) {
        buf[i] = buf[i + 1];
    }
    (*len)--;
    buf[*len] = '\0';
    vga_putc(0x7F);
    for (int i = *pos; i < *len; i++) vga_putc(buf[i]);
    vga_putc(' ');
    for (int i = *pos; i <= *len; i++) vga_putc(0x7F);
}

/* Insert a character at the cursor position, shifting existing text right. */
static void shell_insert_char(char *buf, int c, int *pos, int *len)
{
    if (*len >= SHELL_BUF_SIZE - 1) return;
    for (int i = *len; i > *pos; i--) {
        buf[i] = buf[i - 1];
    }
    buf[*pos] = (char)c;
    (*len)++;
    buf[*len] = '\0';
    for (int i = *pos; i < *len; i++) {
        vga_putc(buf[i]);
    }
    (*pos)++;
    for (int i = *len; i > *pos; i--) {
        vga_putc(0x7F);
    }
}

/*
 * shell_loop — main kernel interactive shell.
 *
 * Reads characters from the keyboard buffer, builds a command line with
 * cursor editing support, and dispatches to handle_command(). Supports
 * history navigation via the Up and Down keys.
 */
void shell_loop(void)
{
    static char input_buffer[SHELL_BUF_SIZE];
    static int input_pos = 0;
    static int input_len = 0;

    if (g_shell_needs_reset) {
        g_shell_needs_reset = 0;
        input_pos = 0;
        input_len = 0;
        g_history_idx = g_history_count;
        for (int i = 0; i < SHELL_BUF_SIZE; i++) input_buffer[i] = '\0';
        shell_emit_prompt();
    }

    for (;;) {
        fbcon_set_cursor_visible(true);
        char c = keyboard_buffer_pop();

        if (c == 0) {
            __asm__("hlt");
            continue;
        }
        fbcon_set_cursor_visible(false);

        if (c == '\n') {
            input_buffer[input_len] = '\0';
            while (input_pos < input_len) {
                vga_putc(0x18);
                input_pos++;
            }
            vga_puts("\n");
            if (input_len > 0) {
                shell_history_add(input_buffer);
            }
            g_history_idx = g_history_count;
            handle_command(input_buffer);

            input_pos = 0;
            input_len = 0;
            input_buffer[0] = '\0';
            shell_emit_prompt();
        }
        else if (c == 0x11) {
            shell_handle_history_up(input_buffer, &input_pos, &input_len);
        }
        else if (c == 0x12) {
            shell_handle_history_down(input_buffer, &input_pos, &input_len);
        }
        else if (c == '\b' || c == 0x7F) {
            shell_handle_backspace(input_buffer, &input_pos, &input_len);
        }
        else if (c == 0x13) {
            /* Left arrow */
            if (input_pos > 0) {
                input_pos--;
                vga_putc(0x7F);
            }
        }
        else if (c == 0x14) {
            /* Right arrow */
            if (input_pos < input_len) {
                vga_putc(0x18);
                input_pos++;
            }
        }
        else if (c >= ' ' && c <= '~') {
            shell_insert_char(input_buffer, c, &input_pos, &input_len);
        }
    }
}

extern void asm_switch_to_user(uint32_t entry_point, uint32_t user_stack_top);

void run_user_program_at(uint32_t entry_point) {
  uint32_t user_stack_top = USER_STACK_TOP;

  uint32_t current_kernel_esp;
  __asm__ __volatile__("mov %%esp, %0" : "=r"(current_kernel_esp));
  tss.esp0 = current_kernel_esp;
  g_user_kernel_esp = current_kernel_esp;

  asm_switch_to_user(entry_point, user_stack_top);
}

/* Old boot media and kernel-shell commands used /name.elf, ./name.elf,
 * /init or a Linux executable in /. Always prefer a real file at that path.
 * Leave ordinary VFS lookups, including execve, exact. */
static uint32_t legacy_program(const char *path, char *resolved) {
  const char *name = path;
  if (*name == '/') name++;
  else if (!strncmp(name, "./", 2)) name += 2;
  int len = strlen(name);
  if (!len || len > VFS_NAME_MAX || strchr(name, '/')) return 0;
  if (len > 4 && !strcmp(name + len - 4, ".elf")) {
    const char *dirs[] = {"/bin/", "/usr/bin/", "/sbin/"};
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) {
      strcpy(resolved, dirs[i]);
      strncat(resolved, name, len - 4);
      uint32_t ino = resolve_path(resolved);
      if (ino) return ino;
    }
  }
  if (!strcmp(name, "init")) strcpy(resolved, "/sbin/init");
  else {
    strcpy(resolved, "/usr/local/bin/");
    strcpy(resolved + strlen(resolved), name);
  }
  return resolve_path(resolved);
}

bool run_user_program_from_file(const char *filepath) {
  dbg_msg("user", "loading program from file");

  /* No on-disk filesystem: cannot load an ELF from ext2, fall back
   * to the kernel shell instead of dereferencing a NULL superblock. */
  if (g_sb == NULL) {
    dbg_msg("user", "no ext2 superblock, skipping init program");
    return false;
  }

  uint32_t inode_num = resolve_path(filepath);
  char resolved[SHELL_CWD_PATH_MAX];
  if (!inode_num && (inode_num = legacy_program(filepath, resolved))) filepath = resolved;

  if (inode_num == 0) {
    dbg_msg("user", "file not found");
    vga_set_color(COLOR_WHITE, COLOR_RED);
    vga_puts("Error: File not found - ");
    vga_puts(filepath);
    vga_puts("\n");
    vga_reset_color();
    return false;
  }

  struct ext2_inode file_inode;
  read_inode(inode_num, g_sb, fs_gdt, &file_inode);

  uint16_t file_type = file_inode.i_mode & 0xF000;
  if (file_type == 0x4000) {
    dbg_msg("user", "target is a directory");
    vga_set_color(COLOR_WHITE, COLOR_RED);
    vga_puts("Error: ");
    vga_puts(filepath);
    vga_puts(" is a directory, not an executable\n");
    vga_reset_color();
    return false;
  }

  if (file_type != 0x8000) {
    dbg_msg("user", "invalid executable type");
    vga_set_color(COLOR_WHITE, COLOR_RED);
    vga_puts("Error: Invalid file type (mode=0x");
    print_hex(file_inode.i_mode);
    vga_puts(")\n");
    vga_reset_color();
    return false;
  }

  if (file_inode.i_size == 0) {
    dbg_msg("user", "file is empty");
    vga_set_color(COLOR_WHITE, COLOR_RED);
    vga_puts("Error: File is empty\n");
    vga_reset_color();
    return false;
  }

  uint32_t *page_directory = paging_create_user_directory();
  if (page_directory == 0) {
    dbg_msg("user", "address space create failed");
    vga_set_color(COLOR_WHITE, COLOR_RED);
    vga_puts("Error: Out of memory creating address space\n");
    vga_reset_color();
    return false;
  }

  struct elf_image image;
  if (!load_elf_program_from_inode(inode_num, page_directory, &image)) {
    dbg_msg("user", "elf load failed");
    vga_set_color(COLOR_WHITE, COLOR_RED);
    vga_puts("Error: Invalid or unsupported ELF\n");
    vga_reset_color();
    paging_destroy_user_directory(page_directory);
    return false;
  }

  vga_set_color(COLOR_GREEN, COLOR_BLACK);
  dbg_msg("user", "launching user program");
  vga_reset_color();

  /* Save kernel stack for fallback when all tasks exit */
  __asm__ __volatile__("mov %%esp, %0" : "=r"(g_user_kernel_esp));

  if (task_create_elf(&image, page_directory, filepath) != 0) {
      paging_destroy_user_directory(page_directory);
      vga_set_color(COLOR_WHITE, COLOR_RED);
      vga_puts("Error: Failed to create task\n");
      vga_reset_color();
      return false;
  }

  /* Switch to user mode by loading the task's kernel stack and iret'ing.
     When the task later exits, do_schedule returns 0 and we continue here. */
  task_set_name(task_last_created_pid(), filepath);
  __asm__ __volatile__("cli" ::: "memory");
  uint32_t new_esp = do_schedule();
  if (new_esp) {
      __asm__ __volatile__(
          "mov %0, %%esp \n"
          "pop %%gs      \n"
          "pop %%fs      \n"
          "pop %%es      \n"
          "pop %%ds      \n"
          "popa          \n"
          "iret          \n"
          :
          : "r"(new_esp)
      );
      __builtin_unreachable();
  }

  __asm__ __volatile__("sti" ::: "memory");
  vga_set_color(COLOR_YELLOW, COLOR_BLACK);
  dbg_msg("user", "program returned");
  vga_reset_color();
  
  return true;
}

/*
 * handle_command — parse and execute a single shell command line.
 *
 * Dispatches to built-in commands (help, ls, cd, clear, etc.) or loads
 * and runs an ELF program from the filesystem. Returns immediately for
 * synchronous commands; the kernel shell loop resumes afterward.
 */
void handle_command(char *cmd)
{
  if (cmd[0] == '\0') return;

  if (strcmp(cmd, "help") == 0) {
    vga_puts("commands: help, ls, clear, cd, ./program, shutdown, reboot\n");
    vga_puts("  - help            Show this help message\n");
    vga_puts("  - ls [path]       List directory contents\n");
    vga_puts("  - cd <path>       Change directory\n");
    vga_puts("  - clear           Clear screen\n");
    vga_puts("  - ./program       Execute program from current directory\n");
    vga_puts("  - /path/program   Execute program from absolute path\n");
    vga_puts("  - mount <mp> <type> [src]  Mount a filesystem (e.g. ramfs)\n");
    vga_puts("  - umount <mp>     Unmount a filesystem\n");
    vga_puts("  - lsmnt           List mounted filesystems\n");
    vga_puts("  - shutdown        Power off (alias: poweroff)\n");
    vga_puts("  - reboot          Restart the computer\n");
  }
  else if (!strcmp(cmd, "shutdown") || !strcmp(cmd, "poweroff") || !strcmp(cmd, "reboot")) {
    int result = system_power(!strcmp(cmd, "reboot") ? POWER_REBOOT : POWER_OFF);
    vga_puts(result == -ENODEV ? "Power operation unavailable\n" : "Power operation failed\n");
  }
  else if (strcmp(cmd, "multitask") == 0) {
    vga_puts("Demonstrating preemptive multitasking...\n");
    vga_puts("Creating two tasks that print A and B alternatingly.\n");

    static uint8_t prog_a[64];
    static uint8_t prog_b[64];
    uint8_t *msg_a = (uint8_t *)"Task A: running\n";
    uint8_t *msg_b = (uint8_t *)"Task B: running\n";

    emit_prog_loop(prog_a, msg_a);
    emit_prog_loop(prog_b, msg_b);

    __asm__ __volatile__("mov %%esp, %0" : "=r"(g_user_kernel_esp));

    task_create((uint32_t)prog_a, kernel_pd, USER_STACK_TOP);
    task_create((uint32_t)prog_b, kernel_pd, USER_STACK_TOP);

    uint32_t new_esp = do_schedule();
    if (new_esp) {
        __asm__ __volatile__(
            "mov %0, %%esp \n"
            "pop %%gs      \n"
            "pop %%fs      \n"
            "pop %%es      \n"
            "pop %%ds      \n"
            "popa          \n"
            "iret          \n"
            :
            : "r"(new_esp)
        );
        __builtin_unreachable();
    }
  }
  else if (strcmp(cmd, "test_ring3") == 0) {
    vga_puts("Switching to Ring 3...\n");

    static uint8_t user_program[40];

    /* Build a minimal Ring-3 program: write a message, then exit. */
    user_program[0] = 0xB8;
    *(uint32_t*)&user_program[1] = SYS_WRITE;

    user_program[5] = 0xBB;
    *(uint32_t*)&user_program[6] = 1;

    user_program[10] = 0xB9;
    *(uint32_t*)&user_program[11] = (uint32_t)user_msg;

    user_program[15] = 0xBA;
    *(uint32_t*)&user_program[16] = 27;

    user_program[20] = 0xCD;
    user_program[21] = 0x80;

    user_program[22] = 0xB8;
    *(uint32_t*)&user_program[23] = SYS_EXIT;

    user_program[27] = 0xBB;
    *(uint32_t*)&user_program[28] = 0;

    user_program[32] = 0xCD;
    user_program[33] = 0x80;

    vga_puts("Launching program with syscall support...\n");
    run_user_program_at((uint32_t)user_program);
  }
  else if (strcmp(cmd, "cat") == 0) {
    vga_puts("cat: Missing filename.\n");
  }
  else if (strcmp(cmd, "cd") == 0) {
    return;
  }
  else if (strncmp(cmd, "cd ", 3) == 0) {
    vfs_cd(cmd + 3);
  }
  else if (strncmp(cmd, "cat ", 4) == 0) {
    vfs_cat(cmd + 4);
  }
  else if (strcmp(cmd, "ls") == 0) {
    vfs_ls(&g_cwd_node);
  }
  else if (strncmp(cmd, "ls ", 3) == 0) {
    char *path = cmd + 3;
    vfs_node_t target;
    if (vfs_resolve_path(path, &target)) {
      if (target.type == VFS_TYPE_DIR) {
        vfs_ls(&target);
      } else {
        vga_puts("ls: ");
        vga_puts(path);
        vga_puts(": Not a directory\n");
      }
    } else {
      vga_puts("ls: No such file or directory\n");
    }
  }
  else if (strcmp(cmd, "clear") == 0) {
    clear_screen();
  }
  else if (strcmp(cmd, "lsmnt") == 0) {
    vfs_list_mounts();
  }
  else if (strcmp(cmd, "mount") == 0) {
    vga_puts("usage: mount <mountpoint> <fstype> [source]\n");
  }
  else if (strncmp(cmd, "mount ", 6) == 0) {
    char *arg = cmd + 6;
    char *mp = arg;
    char *fstype = NULL;
    char *src = NULL;
    /* Split arguments by spaces (mutates cmd buffer — acceptable here). */
    for (char *p = arg; *p; p++) {
        if (*p == ' ') {
            *p = '\0';
            if (!fstype) fstype = p + 1;
            else if (!src) { src = p + 1; break; }
        }
    }
    if (!fstype) {
        vga_puts("mount: missing fstype\n");
    } else {
        int r = vfs_mount(mp, fstype, src, 0);
        if (r == 0) {
            vga_puts("mounted ");
            vga_puts(fstype);
            vga_puts(" on ");
            vga_puts(mp);
            vga_puts("\n");
        } else {
            vga_puts("mount failed\n");
        }
    }
  }
  else if (strcmp(cmd, "umount") == 0) {
    vga_puts("usage: umount <mountpoint>\n");
  }
  else if (strncmp(cmd, "umount ", 7) == 0) {
    if (vfs_umount(cmd + 7)) {
        vga_puts("unmounted\n");
    } else {
        vga_puts("umount: not mounted\n");
    }
  }
  else if (cmd[0] == '/' || strncmp(cmd, "./", 2) == 0) {
    run_user_program_from_file(cmd);
  }
  else {
    vga_set_color(COLOR_WHITE, COLOR_RED);
    vga_puts("unknown command: ");
    vga_puts(cmd);
    vga_puts("\n");
    vga_reset_color();
  }
}

/*
 * Emit a minimal infinite-loop user-mode program that repeatedly writes
 * `msg` via SYS_WRITE (syscall 1, fd 1). The program is assembled as raw
 * x86 machine code and runs in Ring 3 via sys_exec.
 */
static void emit_prog_loop(uint8_t *prog, uint8_t *msg)
{
    int i = 0;
    prog[i++] = 0xB8; /* mov eax, SYS_WRITE */
    *(uint32_t*)&prog[i] = 1; i += 4;
    prog[i++] = 0xBB; /* mov ebx, 1 (stdout) */
    *(uint32_t*)&prog[i] = 1; i += 4;
    prog[i++] = 0xB9; /* mov ecx, msg */
    *(uint32_t*)&prog[i] = (uint32_t)msg; i += 4;
    prog[i++] = 0xBA; /* mov edx, len */
    *(uint32_t*)&prog[i] = 14; i += 4;
    prog[i++] = 0xCD; /* int 0x80 */
    prog[i++] = 0x80;
    /* jmp short loop (backward jump to byte 0) */
    prog[i++] = 0xEB;
    uint8_t jmp_ofs = (uint8_t)(-(int)(i + 1));
    prog[i++] = jmp_ofs;
}

/*
 * kmain — kernel entry point (called from boot.s after GDT/IDT are set up).
 *
 * Initializes all subsystems in order: ATA disk, GDT (already done by boot),
 * IDT, memory manager, framebuffer, ext2 filesystem, VFS, TTY, mouse, and
 * finally launches the init program specified via the Multiboot cmdline
 * (default: ./desktop.elf). After init exits, drops into the kernel shell.
 */
void kmain(uint32_t mb_magic, uint32_t mb_info_addr) {
   serial_init();
    dmesg_init();
    console_init();
    if (mb_magic != 0x2BADB002u) mb_info_addr = 0;
    int early_gop = init_early_gop_console(mb_info_addr);
    if (!early_gop) clear_screen();
    dbg_msg("boot", "kmain entry");
    dbg_kv("boot", "mb_magic", mb_magic);
    dbg_kv("boot", "mb_info", mb_info_addr);
    g_mb_info_addr = mb_info_addr;
    parse_init_cmdline(mb_info_addr);
  gdt_init();
  task_fp_init();
  dbg_msg("boot", "gdt initialized");
  idt_init();
  dbg_msg("boot", "idt initialized");
  memory_init(mb_magic, mb_info_addr);
  apic_prepare_pic_mode();
  acpi_init();
  dbg_msg("boot", "kernel booting");

  /* memory_init preserved the validated GOP mapping and console. */
  int fb_ok = early_gop;

  if (!fb_ok) {
      dbg_msg("fb", "GRUB framebuffer not available, trying Bochs VBE");
      if (bochs_vbe_init_fb() == 0) {
          fbcon_init();
          clear_screen();
          fb_ok = 1;
      }
  }

  if (fb_ok) {
      dbg_msg("fb", "framebuffer console active");
  } else {
      dbg_msg("fb", "no framebuffer, using VGA text mode");
  }

  __attribute__((aligned(8))) static uint8_t sb_buffer[1024];
  __attribute__((aligned(8))) static uint8_t gdt_buffer[4096];

  /* Route drives 0/1 through AHCI when a SATA controller is present.
   * Must run after memory_init() (PCI enumeration kmallocs) and before
   * the ext2 probe below. */
  if (!disk_boot_module_init(mb_magic, mb_info_addr) || requested_drive >= 0) {
      if (!disk_ahci_init() && !ata_init()) dbg_msg("ata", "no legacy ATA device");
  }

  struct ext2_superblock *sb = (struct ext2_superblock *)sb_buffer;

  if (probe_ext2_partition(requested_drive, sb)) {
    dbg_msg("fs", "ext2 magic ok");
    fs_init((struct ext2_superblock *)sb_buffer);
    dbg_kv("fs", "superblock_block_size", 1024 << sb->s_log_block_size);
    dbg_kv("fs", "first_data_block", sb->s_first_data_block);
    dbg_kv("fs", "runtime_block_size", g_block_size);

    uint32_t fs_gdt_block_id = sb->s_first_data_block + 1;

    read_fs_block(fs_gdt_block_id, gdt_buffer);

    fs_gdt = (struct ext2_group_desc *)gdt_buffer;
    g_sb = sb;
    dbg_kv("fs", "fs_gdt_addr", (uint32_t)&fs_gdt);
    dbg_kv("fs", "fs_gdt_value", (uint32_t)fs_gdt);
    dbg_kv("fs", "gdt0_inode_table", fs_gdt[0].bg_inode_table);

    if (fs_gdt[0].bg_inode_table == 0 || fs_gdt[0].bg_inode_table > 0x10000) {
      dbg_msg("fs", "fatal: gdt corrupted or wrong buffer offset");
      g_sb = NULL;   /* fall back to ramfs root */
    } else {
      struct ext2_inode root_inode;
      read_inode(2, sb, fs_gdt, &root_inode);
      if (!((root_inode.i_mode & 0xF000) == 0x4000)) {
        dbg_kv("fs", "root_inode_mode", root_inode.i_mode);
        g_sb = NULL; /* not a usable ext2 root, fall back */
      } else {
        dbg_msg("fs", "root inode is a directory");
      }
    }
  } else {
    dbg_msg("fs", "not an ext2 filesystem, using in-memory root");
    g_sb = NULL;
  }

  /* Always initialize the VFS; vfs_init() mounts ext2 at "/" when
   * available, otherwise falls back to a ramfs root so the shell
   * can still run without panicking. */
  extern void vfs_init(void);
  vfs_init();
  dbg_msg("fs", "vfs initialized");

  tty_init();
  dbg_msg("tty", "tty initialized");

  keyboard_init();
  mouse_init();
  usb_init();
  net_init(network_dhcp);

  dbg_msg("boot", "interrupts enabled");
  __asm__ __volatile__("sti");
  /* Boot complete: clear the screen and stop echoing kernel logs to it.
   * Everything stays in the ring buffer for dmesg. */
  boot_clear_log();
  auto_enter_user_mode(requested_drive >= 0 && (!g_sb || g_root_drive != (uint32_t)requested_drive));

  while (1);
}

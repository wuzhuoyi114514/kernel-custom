#include <stdint.h>
#include <stddef.h>
#include "ext2.h"
#include "ata.h"
#include "debug.h"
#include "keyboard.h"
#include "idt.h"
#include "vga.h"
#include "path.h"
#include "memory.h"
#include "fb.h"
#include "string.h"
#include "fs_runtime.h"
#include "shell_state.h"
#include "io.h"
#include "panic.h"
#include "gdt.h"
#include "shell_api.h"
#include "syscall.h"
#include "vfs.h"
#include "mount.h"
#include "task.h"
#include "tty.h"
#include "window.h"
#include "mouse.h"

#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_CODE   0x1B  // 0x18 | 3
#define GDT_USER_DATA   0x23  // 0x20 | 3
#define GDT_TSS         0x28  // TSS 的选择子
#define SHELL_BUF_SIZE 256
#define MAX_HISTORY 30  // 最多保存 30 条历史记录

char g_init_path[128] = "./desktop.elf";

static void parse_init_cmdline(uint32_t mb_info_addr) {
    struct multiboot_info *mb = (struct multiboot_info *)mb_info_addr;
    if (!(mb->flags & (1 << 2)) || mb->cmdline == 0) return;
    const char *cmdline = (const char *)mb->cmdline;
    const char *prefix = "init=";
    for (const char *p = cmdline; *p; p++) {
        int match = 1;
        for (int i = 0; prefix[i]; i++) {
            if (p[i] != prefix[i]) { match = 0; break; }
        }
        if (match) {
            const char *val = p + 5;
            int i = 0;
            while (val[i] && val[i] != ' ' && i < 127) {
                g_init_path[i] = val[i];
                i++;
            }
            g_init_path[i] = '\0';
            return;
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

struct gdt_entry gdt[6];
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

void tss_init(uint32_t ss0, uint32_t esp0) {
  uint32_t base = (uint32_t)&tss;
  uint32_t limit = sizeof(tss) - 1;

  for(int i = 0; i < sizeof(tss); i++) ((char*)&tss)[i] = 0;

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

void handle_command(char *cmd);
void shell_backspace(int *pos);
void shell_loop(void);
extern void user_exit_return_stub(void);
static const char *user_msg = "Hello from Ring 3 Syscall!\n";

void generic_exception_handler(uint32_t vector, uint32_t esp) {
    uint32_t *stack = (uint32_t *)esp;
    uint32_t eip = stack[13];
    uint32_t error_code = (vector >= 10 && vector <= 14) ? stack[14] : 0;

    (void)error_code;

    const char *names[] = {
        "#DE Divide Error", "", "", "", "", "", "", "",
        "#NM Device Not Available", "", "#DF Double Fault",
        "", "#TS Invalid TSS", "#NP Segment Not Present",
        "#SS Stack-Segment Fault", "#GP General Protection Fault",
        "#PF Page Fault"
    };
    const char *name = (vector < 17) ? names[vector] : "Unknown Exception";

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

uint32_t c_syscall_handler(struct syscall_regs *regs) {
  uint32_t syscall_num = regs->eax;

  switch (syscall_num) {
    case SYS_WRITE: {
                if (regs->ebx != 1 && regs->ebx != 2) {
                    regs->eax = (uint32_t)-1;
                    break;
                }

                const char *buf = (const char *)regs->ecx;
                uint32_t len = regs->edx;
                tty_write(buf, len);
                regs->eax = len;
                break;
            }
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
        char *buf = (char *)regs->ecx;
        uint32_t max_len = regs->edx;
        regs->eax = (uint32_t)tty_read(buf, max_len);
        break;
      }
    case SYS_EXEC: {
                const char *filepath = (const char *)regs->ebx;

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

                uint32_t entry_point = 0;
                if (!load_elf_program_from_inode(inode_num, page_directory, &entry_point)) {
                    dbg_msg("exec", "elf load failed");
                    paging_destroy_user_directory(page_directory);
                    regs->eax = (uint32_t)-1;
                    break;
                }

                /* Save the shell's kernel stack so the scheduler can restore
                   it after the child exits. */
                current_task->kernel_esp = (uint32_t)regs;

                /* Create the child task. */
                if (task_create(entry_point, page_directory, USER_STACK_TOP) != 0) {
                    dbg_msg("exec", "task_create failed");
                    paging_destroy_user_directory(page_directory);
                    regs->eax = (uint32_t)-1;
                    break;
                }
                uint32_t child_pid = task_last_created_pid();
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
    default:
            dbg_kv("syscall", "unknown", syscall_num);
            regs->eax = (uint32_t)-1;
            break;
  }
  return (uint32_t)regs;
}

uint32_t timer_c_handler(uint32_t esp)
{
    if (current_task) {
        current_task->kernel_esp = esp;
        current_task->state = TASK_READY;
    }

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

void shell_loop(void)
{
  static char input_buffer[SHELL_BUF_SIZE];
  static int pos = 0;
  static int len = 0;

  if (g_shell_needs_reset) {
    g_shell_needs_reset = 0;
    pos = 0;
    len = 0;
    for (int i = 0; i < SHELL_BUF_SIZE; i++) input_buffer[i] = '\0';
    vga_set_color(COLOR_GREEN, COLOR_BLACK);
    vga_puts("Kernel:");
    vga_set_color(COLOR_LIGHT_CYAN, COLOR_BLACK);
    vga_puts(g_cwd_path);
    vga_set_color(COLOR_WHITE, COLOR_BLACK);
    vga_puts("> ");
  }

  while (1)
  {
    char c = keyboard_buffer_pop();

    if (c == 0)
    {
      __asm__("hlt");
      continue;
    }

    if (c == '\n')
    {
      input_buffer[pos] = '\0';

      vga_puts("\n");
      if (pos > 0) {
        if (g_history_count == 0 || strcmp(g_history[(g_history_count - 1) % MAX_HISTORY], input_buffer) != 0) {
          if (g_history_count < MAX_HISTORY) {
            strcpy(g_history[g_history_count], input_buffer);
            g_history_count++;
          } else {
            for (int i = 1; i < MAX_HISTORY; i++) {
              strcpy(g_history[i - 1], g_history[i]);
            }
            strcpy(g_history[MAX_HISTORY - 1], input_buffer);
          }
        }
      }
        g_history_idx = g_history_count;

      handle_command(input_buffer);

      pos = 0;
      len = 0;

      vga_set_color(COLOR_GREEN, COLOR_BLACK);
      vga_puts("Kernel:");
      vga_set_color(COLOR_LIGHT_CYAN, COLOR_BLACK);
      vga_puts(g_cwd_path);
      vga_set_color(COLOR_WHITE, COLOR_BLACK);
      vga_puts("> ");
    }
    else if (c == 0x11)
    {
      if (g_history_count > 0 && g_history_idx > 0) {
        g_history_idx--;

        for (int i = 0; i < pos; i++) {
          vga_putc('\b'); vga_putc(' '); vga_putc('\b');
        }

        strcpy(input_buffer, g_history[g_history_idx]);
        pos = strlen(input_buffer);

        vga_puts(input_buffer);
      }
    }

    else if (c == 0x12)
    {
      if (g_history_idx < g_history_count) {
        g_history_idx++;

        for (int i = 0; i < pos; i++) {
          vga_putc('\b'); vga_putc(' '); vga_putc('\b');
        }

        if (g_history_idx == g_history_count) {
          input_buffer[0] = '\0';
          pos = 0;
        } else {
          strcpy(input_buffer, g_history[g_history_idx]);
          pos = strlen(input_buffer);
          vga_puts(input_buffer);
        }
      }
    }
    else if (c == '\b')
    {
      if (pos > 0) {
        pos--;
        for (int i = pos; i < len - 1; i++) {
          input_buffer[i] = input_buffer[i + 1];
        }
        len--;
        vga_putc('\b');
        for (int i = pos; i < len; i++) vga_putc(input_buffer[i]);
        vga_putc(' ');

        for (int i = 0; i < (len + 1 - pos); i++) {
          vga_putc('\b');
        }
      }
    }
    else if (c == 0x13)
    {
      if (pos > 0) {
        pos--;
        vga_putc(0x7F);
      }
    }

    else if (c == 0x14)
    {
      if (pos < len) {
        vga_putc(0x18);
        pos++;
      }
    }
    else
    {
      if (len < SHELL_BUF_SIZE - 1) {
        for (int i = len; i > pos; i--) {
          input_buffer[i] = input_buffer[i - 1];
        }
        input_buffer[pos] = c;
        len++;

        for (int i = pos; i < len; i++) {
          vga_putc(input_buffer[i]);
        }
        pos++;

        for (int i = len; i > pos; i--) {
          vga_putc('\b');
        }
      }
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

bool run_user_program_from_file(const char *filepath) {
  dbg_msg("user", "loading program from file");

  /* No on-disk filesystem: cannot load an ELF from ext2, fall back
   * to the kernel shell instead of dereferencing a NULL superblock. */
  if (g_sb == NULL) {
    dbg_msg("user", "no ext2 superblock, skipping init program");
    return false;
  }

  uint32_t inode_num = resolve_path(filepath);
  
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

  uint32_t entry_point = 0;
  if (!load_elf_program_from_inode(inode_num, page_directory, &entry_point)) {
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

  if (task_create(entry_point, page_directory, USER_STACK_TOP) != 0) {
      paging_destroy_user_directory(page_directory);
      vga_set_color(COLOR_WHITE, COLOR_RED);
      vga_puts("Error: Failed to create task\n");
      vga_reset_color();
      return false;
  }

  /* Switch to user mode by loading the task's kernel stack and iret'ing.
     When the task later exits, do_schedule returns 0 and we continue here. */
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

  vga_set_color(COLOR_YELLOW, COLOR_BLACK);
  dbg_msg("user", "program returned");
  vga_reset_color();
  
  return true;
}

void handle_command(char *cmd)
{
  if (strcmp(cmd, "help") == 0) {
    vga_puts("commands: help, ls, clear, cd, ./program\n");
    vga_puts("  - help            Show this help message\n");
    vga_puts("  - ls [path]       List directory contents\n");
    vga_puts("  - cd <path>       Change directory\n");
    vga_puts("  - clear           Clear screen\n");
    vga_puts("  - ./program       Execute program from current directory\n");
    vga_puts("  - /path/program   Execute program from absolute path\n");
    vga_puts("  - mount <mp> <type> [src]  Mount a filesystem (e.g. ramfs)\n");
    vga_puts("  - umount <mp>     Unmount a filesystem\n");
    vga_puts("  - lsmnt           List mounted filesystems\n");
  }
  else if (strcmp(cmd, "multitask") == 0) {
      vga_puts("Demonstrating preemptive multitasking...\n");
      vga_puts("Creating two tasks that print A and B alternatingly.\n");

      static uint8_t prog_a[64];
      static uint8_t prog_b[64];
      uint8_t *msg_a = (uint8_t *)"Task A: running\n";
      uint8_t *msg_b = (uint8_t *)"Task B: running\n";

      for (int p = 0; p < 2; p++) {
          uint8_t *prog = (p == 0) ? prog_a : prog_b;
          uint8_t *msg  = (p == 0) ? msg_a  : msg_b;

          int i = 0;
          /* loop: */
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
          /* jmp loop */
          prog[i++] = 0xEB; /* jmp short */
          uint8_t jmp_ofs = (uint8_t)(-(int)(i + 1));
          prog[i++] = jmp_ofs;
      }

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
    char *path = cmd + 3;
    vfs_cd(path);
  }
  else if (strncmp(cmd, "cat ", 4) == 0) {
    char *filename = cmd + 4;
    vfs_cat(filename);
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
    /* split by spaces */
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
  else if (cmd[0] == 0) {
    return;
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

void kmain(uint32_t mb_magic, uint32_t mb_info_addr) {
   serial_init();
    dbg_msg("boot", "kmain entry");
    dbg_kv("boot", "mb_magic", mb_magic);
    dbg_kv("boot", "mb_info", mb_info_addr);
    *(uint16_t*)0xB8000 = 0x4F41;
    if (!ata_init()) {
        dbg_msg("ata", "no ATA device, continuing without disk");
    }
    g_mb_info_addr = mb_info_addr;
    parse_init_cmdline(mb_info_addr);
  clear_screen();
  gdt_init();
  dbg_msg("boot", "gdt initialized");
  idt_init();
  dbg_msg("boot", "idt initialized");
  memory_init(mb_magic, mb_info_addr);
  dbg_msg("boot", "kernel booting");

  struct multiboot_info *mb = (struct multiboot_info *)mb_info_addr;
  dbg_kv("fb", "mb_flags", mb->flags);
  int fb_ok = 0;
  if (mb->flags & (1 << 12)) {
      dbg_kv("fb", "GRUB fb_addr", (uint32_t)mb->framebuffer_addr);
      dbg_kv("fb", "GRUB fb_type", mb->framebuffer_type);
      dbg_kv("fb", "GRUB fb_bpp", mb->framebuffer_bpp);
  }
  if (mb->flags & (1 << 12) && mb->framebuffer_type != 2 &&
      mb->framebuffer_addr != 0xB8000 && mb->framebuffer_bpp == 32) {
      uint64_t fb_addr = mb->framebuffer_addr;
      uint32_t fb_pitch = mb->framebuffer_pitch;
      uint32_t fb_width = mb->framebuffer_width;
      uint32_t fb_height = mb->framebuffer_height;
      uint8_t  fb_bpp = mb->framebuffer_bpp;

      dbg_msg("fb", "framebuffer available from GRUB");
      dbg_kv("fb", "addr", (uint32_t)fb_addr);
      dbg_kv("fb", "width", fb_width);
      dbg_kv("fb", "height", fb_height);
      dbg_kv("fb", "pitch", fb_pitch);
      dbg_kv("fb", "bpp", fb_bpp);

      uint32_t fb_size = fb_pitch * fb_height;
      uint32_t fb_start = (uint32_t)fb_addr & 0xFFFFF000;
      uint32_t fb_end = ((uint32_t)fb_addr + fb_size + 0xFFF) & 0xFFFFF000;
      for (uint32_t vaddr = fb_start; vaddr < fb_end; vaddr += 0x1000) {
          page_map(kernel_pd, vaddr, vaddr, PAGE_WRITE);
      }
      paging_switch_directory(kernel_pd);

      fb_init(fb_addr, fb_width, fb_height, fb_pitch, fb_bpp);
      fb_ok = 1;
  }

  if (!fb_ok) {
      dbg_msg("fb", "GRUB framebuffer not available, trying Bochs VBE");
      if (bochs_vbe_init_fb() == 0) {
          fb_ok = 1;
      }
  }

  if (fb_ok) {
      fb_draw_color_bars();
      dbg_msg("fb", "color bars drawn");
      /* Switch the console from VGA text to the framebuffer */
      extern void fbcon_init(void);
      fbcon_init();
      clear_screen();   /* repaint console background on fb */
  } else {
      dbg_msg("fb", "no framebuffer, using VGA text mode");
  }

  __attribute__((aligned(8))) static uint8_t sb_buffer[1024];
  __attribute__((aligned(8))) static uint8_t gdt_buffer[4096];

  probe_ext2_partition();
  disk_read(ext2_start_lba + 2, sb_buffer, 2);
  dbg_msg("fs", "superblock read complete");
  struct ext2_superblock *sb = (struct ext2_superblock *)sb_buffer;

  if (sb->s_magic == 0xEF53) {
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

  while (inb(0x64) & 0x02);
  outb(0x60, 0xF4);
  while (!(inb(0x64) & 0x01));
  inb(0x60);
  while (inb(0x64) & 0x01) inb(0x60);

  mouse_init();

  dbg_msg("boot", "interrupts enabled");
  __asm__ __volatile__("sti");
  extern void auto_enter_user_mode(void);
  auto_enter_user_mode();

  while (1);
}

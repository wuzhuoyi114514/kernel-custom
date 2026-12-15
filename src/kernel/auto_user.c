#include "vga.h"
#include "auto_user.h"
#include "shell_api.h"
#include "memory.h"
#include "usb.h"
#include "keyboard.h"
#include "tty.h"
#include "string.h"

extern void run_shell(void);
extern char g_init_path[];

static void input_status_text(const char *text) {
  tty_write(text, strlen(text));
}

static void input_status_hex(uint32_t value) {
  static const char digits[] = "0123456789ABCDEF";
  char text[8];
  for (unsigned i = 0; i < sizeof(text); i++)
    text[i] = digits[(value >> (28u - i * 4u)) & 15u];
  tty_write(text, sizeof(text));
}

void auto_enter_user_mode(bool disk_unavailable) {
  clear_screen();
  if (disk_unavailable)
    input_status_text("Warning: requested disk unavailable. RAM root changes will be lost on reboot.\n");

  /* Keep the input result visible on machines without serial logging, even
   * when no keyboard is available to run dmesg from the shell. */
  struct usb_input_status input;
  usb_input_status(&input);
  if (!input.running) {
    const char msg[] = "USB input controller unavailable.\n";
    tty_write(msg, sizeof(msg) - 1);
    input_status_text("Reason: ");
    input_status_text(input.error ? input.error : "unknown");
    input_status_text("\nDetail: 0x");
    input_status_hex(input.error_detail);
    input_status_text(" PCI: 0x");
    input_status_hex(input.pci_id);
    input_status_text("\nMMIO: 0x");
    input_status_hex(input.mmio_high);
    input_status_hex(input.mmio_low);
    input_status_text("\n");
    if (input.mmio_high)
      input_status_text("Disable Above 4G Decoding in firmware and retry.\n");
  } else {
    const char msg[] = "Native USB keyboards at startup: ";
    tty_write(msg, sizeof(msg) - 1);
    char count[4];
    int n = 0;
    if (input.keyboards >= 10) count[n++] = '0' + input.keyboards / 10;
    count[n++] = '0' + input.keyboards % 10;
    count[n++] = '\n';
    tty_write(count, n);
  }
  struct keyboard_status keyboard;
  keyboard_get_status(&keyboard);
  input_status_text(keyboard.ps2_initialized ? "PS/2: ready. " : "PS/2: unavailable. ");
  input_status_text("Live status: cat /proc/input\n");

  if (run_user_program_from_file(g_init_path)) {
  } else {
    vga_puts("init: ");
    vga_puts(g_init_path);
    vga_puts(": not found, falling back to kernel shell\n");
    run_shell();
  }
}

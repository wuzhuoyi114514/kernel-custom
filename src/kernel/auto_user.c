#include "vga.h"
#include "shell_api.h"
#include "memory.h"

extern void run_shell(void);
extern char g_init_path[];

void auto_enter_user_mode() {
  clear_screen();

  if (run_user_program_from_file(g_init_path)) {
  } else {
    vga_puts("init: ");
    vga_puts(g_init_path);
    vga_puts(": not found, falling back to kernel shell\n");
    run_shell();
  }
}
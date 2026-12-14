#ifndef CONSOLE_H
#define CONSOLE_H

/*
 * Console Engine — central output path for kernel logging.
 *
 *  1. Log Buffer: every message is unconditionally stored in the in-memory
 *     dmesg ring buffer, so all printk()/dbg_* output survives even after
 *     the screen has been cleared.
 *  2. Screen gating: text is echoed to video memory only while the boot log
 *     is visible (log_visible) and boot_silent is not set.
 *
 * Boot flow:
 *     console_init()            -> log_visible = 1
 *     ... printk/dbg_msg ...    -> ring buffer + screen
 *     boot_clear_log()          -> clear_screen(); log_visible = 0
 *     hand off to shell/GUI     -> userland owns the screen
 */

#include <stdint.h>

void console_init(void);
void console_set_log_visible(int v);
int  console_log_visible(void);
void console_set_boot_silent(int v);
void console_write(const char *msg);
void boot_clear_log(void);
void printk(const char *fmt, ...);

#endif
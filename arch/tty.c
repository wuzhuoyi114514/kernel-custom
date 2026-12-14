#include "tty.h"
#include "keyboard.h"
#include "vga.h"
#include "debug.h"
#include "fbcon.h"
#include "fb.h"

static struct {
    int echo;
} tty;

void tty_init(void) {
    tty.echo = 1;
}

static char tty_wait_raw(void) {
    char c;
    fbcon_set_cursor_visible(true);
    for (;;) {
        __asm__ __volatile__("cli");
        c = keyboard_buffer_pop();
        if (c != 0) {
            fbcon_set_cursor_visible(false);
            __asm__ __volatile__("sti");
            return c;
        }
        __asm__ __volatile__("sti; hlt");
    }
}

static void tty_draw_tail(const char *line, int pos, int len) {
    for (int i = pos; i < len; i++)
        vga_putc(line[i]);
    vga_putc(' ');
    for (int i = 0; i < len - pos + 1; i++)
        vga_putc(0x7F);
}

static void tty_erase_line(int pos, int old_len) {
    for (int i = 0; i < pos; i++)
        vga_putc(0x7F);
    for (int i = 0; i < old_len; i++)
        vga_putc(' ');
    for (int i = 0; i < old_len; i++)
        vga_putc(0x7F);
}

int tty_read(char *buf, int len) {
    char line[TTY_LINE_SIZE];
    int pos = 0, line_len = 0;
    line[0] = '\0';

    for (;;) {
        char c = tty_wait_raw();

        if (c == '\n') {
            if (tty.echo) {
                for (int i = pos; i < line_len; i++) vga_putc(0x18);
                vga_putc('\n');
            }
            int i;
            for (i = 0; i < line_len && i < len - 1; i++)
                buf[i] = line[i];
            if (i < len - 1) {
                buf[i] = '\n';
                buf[i + 1] = '\0';
                return i + 1;
            }
            buf[i] = '\0';
            return i;
        }

        if (c == '\b' || c == 0x7F) {
            if (pos <= 0) continue;
            pos--;
            for (int i = pos; i < line_len - 1; i++)
                line[i] = line[i + 1];
            line_len--;
            line[line_len] = '\0';

            if (tty.echo) {
                vga_putc(0x7F);
                tty_draw_tail(line, pos, line_len);
            }
            continue;
        }

        if (c == 0x13) {
            if (pos > 0) {
                pos--;
                if (tty.echo) vga_putc(0x7F);
            }
            continue;
        }

        if (c == 0x14) {
            if (pos < line_len) {
                pos++;
                if (tty.echo) vga_putc(0x18);
            }
            continue;
        }

        if (c == 0x15) {
            if (tty.echo)
                tty_erase_line(pos, line_len);
            pos = 0;
            line_len = 0;
            line[0] = '\0';
            continue;
        }

        if (c == 0x04) {
            if (line_len == 0) {
                buf[0] = '\0';
                return 0;
            }
            continue;
        }

        if (c == 0x03) {
            if (tty.echo)
                vga_puts("^C\n");
            buf[0] = '\0';
            return -2;
        }

        if (c < ' ' || c > '~' || line_len >= TTY_LINE_SIZE - 1)
            continue;

        for (int i = line_len; i > pos; i--)
            line[i] = line[i - 1];
        line[pos] = c;
        pos++;
        line_len++;
        line[line_len] = '\0';

        if (tty.echo) {
            vga_putc(c);
            if (pos < line_len) {
                for (int i = pos; i < line_len; i++)
                    vga_putc(line[i]);
                for (int i = pos; i < line_len; i++)
                    vga_putc(0x7F);
            }
        }
    }
}

char tty_read_raw(void) {
    return tty_wait_raw();
}

void tty_write(const char *buf, int len) {
    if (len <= 0) return;
    if (fb_is_ready()) {
        fbcon_write(buf, (uint32_t)len);
        for (int i = 0; i < len; i++) serial_putc(buf[i]);
        return;
    }
    for (int i = 0; i < len; i++) {
        serial_putc(buf[i]);
        vga_putc(buf[i]);
    }
}

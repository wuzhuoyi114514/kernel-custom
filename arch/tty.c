#include "tty.h"
#include "keyboard.h"
#include "vga.h"
#include "debug.h"

static struct {
    int echo;
} tty;

void tty_init(void) {
    tty.echo = 1;
}

static char tty_wait_raw(void) {
    char c;
    for (;;) {
        __asm__ __volatile__("cli");
        c = keyboard_buffer_pop();
        if (c != 0) {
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
        vga_putc('\b');
}

static void tty_erase_line(int old_len) {
    for (int i = 0; i < old_len; i++)
        vga_putc('\b');
    for (int i = 0; i < old_len; i++)
        vga_putc(' ');
    for (int i = 0; i < old_len; i++)
        vga_putc('\b');
}

int tty_read(char *buf, int len) {
    char line[TTY_LINE_SIZE];
    int pos = 0, line_len = 0;
    line[0] = '\0';

    for (;;) {
        char c = tty_wait_raw();

        if (c == '\n') {
            vga_putc('\n');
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

            if (tty.echo)
                tty_draw_tail(line, pos, line_len);
            continue;
        }

        if (c == 0x15) {
            if (tty.echo)
                tty_erase_line(line_len);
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
            pos = 0;
            line_len = 0;
            line[0] = '\0';
            continue;
        }

        if (line_len >= TTY_LINE_SIZE - 1)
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
                    vga_putc('\b');
            }
        }
    }
}

char tty_read_raw(void) {
    return tty_wait_raw();
}

void tty_write(const char *buf, int len) {
    for (int i = 0; i < len; i++) {
        serial_putc(buf[i]);
        vga_putc(buf[i]);
    }
}

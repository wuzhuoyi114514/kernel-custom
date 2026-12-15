/* Small ASCII editor for the native VGA/GOP console. */
#include "fileops.h"

#define LIMIT 65536
#define WIDTH 78
#define ROWS 20

static char text[LIMIT + 1];
static int size, pos, dirty;
static const char *path;
static const char *message;

static int load_file(void) {
    struct stat st;
    if (sys_stat(path, &st)) { message = "New file"; return 0; }
    if (!IS_FILE(st)) return complain("edit", path, "not a regular file");
    int fd = open(path, O_RDONLY);
    if (fd < 0) return complain("edit", path, "cannot open");
    int n;
    while ((n = read(fd, text + size, sizeof(text) - size)) > 0) size += n;
    close(fd);
    if (n < 0) return complain("edit", path, "read failed");
    if (size > LIMIT) return complain("edit", path, "file exceeds 64 KiB");
    for (int i = 0; i < size; i++) {
        char c = text[i];
        if ((c < ' ' || c > '~') && c != '\t' && c != '\n' && c != '\r')
            return complain("edit", path, "expected ASCII text");
    }
    message = "Opened";
    return 0;
}

static void save_file(void) {
    char tmp[PATH_CAP];
    int fd = start_replace(path, tmp);
    if (fd < 0 || finish_replace(fd, tmp, path, write_all(fd, text, size))) {
        message = "Save failed. Buffer kept. Ctrl+O to retry.";
        return;
    }
    dirty = 0;
    message = "Saved";
}

static int line_start(int at) {
    while (at && text[at - 1] != '\n') at--;
    return at;
}

static int line_end(int at) {
    while (at < size && text[at] != '\n') at++;
    return at;
}

static void vertical(int down) {
    int start = line_start(pos), column = pos - start;
    if (down) {
        start = line_end(pos);
        if (start == size) return;
        start++;
    } else {
        if (!start) return;
        start = line_start(start - 1);
    }
    int end = line_end(start);
    pos = start + column < end ? start + column : end;
}

/* Redraw changed rows only. The console also mirrors writes to COM1. */
static void row(int y, const char *s, int n) {
    static char previous[ROWS + 3][WIDTH + 1];
    char buf[WIDTH + 1];
    if (n > WIDTH) n = WIDTH;
    for (int i = 0; i < n; i++) buf[i] = s[i] == '\t' ? ' ' : s[i] == '\r' ? '^' : s[i];
    buf[n] = 0;
    if (!strcmp(buf, previous[y])) return;
    int old = strlen(previous[y]);
    strcpy(previous[y], buf);
    while (n < old) buf[n++] = ' ';
    sys_tty_move(0, y);
    write_all(1, buf, n);
}

static void render(void) {
    static int top, left;
    int start = line_start(pos), column = pos - start, current = 0;
    for (int i = 0; i < start; i++) if (text[i] == '\n') current++;
    if (current < top) top = current;
    if (current >= top + ROWS) top = current - ROWS + 1;
    if (column < left) left = column;
    if (column >= left + WIDTH) left = column - WIDTH + 1;
    char title[PATH_CAP + 10] = "edit   ";
    title[5] = dirty ? '*' : ' ';
    strcpy(title + 7, path);
    row(0, title, strlen(title));
    int at = 0;
    for (int i = 0; i < top; i++) at = line_end(at) + 1;
    for (int y = 1; y <= ROWS; y++) {
        if (at > size) { row(y, "~", 1); continue; }
        int end = line_end(at);
        if (at + left < end) row(y, text + at + left, end - at - left);
        else row(y, "", 0);
        at = end + 1;
    }
    const char *keys = "Ctrl+O Save    Ctrl+X Exit    Ctrl+A/E Line start/end    Ctrl+D Delete";
    row(ROWS + 1, keys, strlen(keys));
    row(ROWS + 2, message, strlen(message));
    sys_tty_move(column - left, 1 + current - top);
}

int main(int argc, char **argv) {
    if (argc != 2 || !*argv[1] || strlen(argv[1]) >= PATH_CAP) return usage("edit FILE");
    path = argv[1];
    if (!sys_isatty(0) || !sys_isatty(1)) return complain("edit", path, "requires a terminal");
    if (load_file()) return 1;
    if (sys_tty_move(WIDTH, ROWS + 2) < 0) return complain("edit", path, "screen too small");
    sys_clear();
    int confirm = 0;
    for (;;) {
        render();
        char ch;
        if (read(0, &ch, 1) != 1) return 1;
        if (ch == 24) {
            if (!dirty || confirm) break;
            message = "Unsaved changes. Ctrl+X again to discard, Ctrl+O to save.";
            confirm = 1;
            continue;
        }
        confirm = 0;
        message = "";
        if (ch == 15) save_file();
        else if (ch == 0x11 || ch == 0x12) vertical(ch == 0x12);
        else if (ch == 0x13) { if (pos) pos--; }
        else if (ch == 0x14) { if (pos < size) pos++; }
        else if (ch == 1) pos = line_start(pos);
        else if (ch == 5) pos = line_end(pos);
        else if (ch == 4 || ch == '\b' || ch == 127) {
            if (ch == 4) { if (pos == size) continue; }
            else { if (!pos) continue; pos--; }
            memmove(text + pos, text + pos + 1, size - pos - 1);
            size--;
            dirty = 1;
        } else if (ch == '\n' || ch == '\t' || (ch >= ' ' && ch <= '~')) {
            if (size == LIMIT) { message = "Buffer full (64 KiB)"; continue; }
            memmove(text + pos + 1, text + pos, size - pos);
            text[pos++] = ch;
            size++;
            dirty = 1;
        }
    }
    sys_clear();
    putchar('\n');
    return 0;
}

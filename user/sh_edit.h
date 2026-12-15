#ifndef SH_EDIT_H
#define SH_EDIT_H

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#define HISTORY_SIZE 16

static char history[HISTORY_SIZE][LINE_BUF];
static int history_count;

static void remember(const char *line) {
    if (!*skip_spaces(line) || (history_count && !strcmp(line, history[history_count - 1]))) return;
    if (history_count == HISTORY_SIZE) {
        history_count--;
        memmove(history, history + 1, history_count * LINE_BUF);
    }
    strcpy(history[history_count++], line);
}

static void repeat_char(char ch, int count) {
    char block[64];
    memset(block, ch, sizeof(block));
    while (count > 0) {
        int chunk = count > (int)sizeof(block) ? (int)sizeof(block) : count;
        write(1, block, chunk);
        count -= chunk;
    }
}

static void redraw(const char *line, int from, int pos, int length, int old_length) {
    write(1, line + from, length - from);
    repeat_char(' ', old_length - length);
    repeat_char(0x7f, (old_length > length ? old_length : length) - pos);
}

static void match_name(char *match, const char *prefix, const char *name) {
    if (!*name || strncmp(name, prefix, strlen(prefix))) return;
    if (!*match) strcpy(match, name);
    else {
        int common = 0;
        while (match[common] && match[common] == name[common]) common++;
        match[common] = '\0';
    }
}

static void match_directory(char *match, const char *dir, const char *prefix, int programs) {
    int fd = open(dir, O_RDONLY);
    if (fd < 0) return;
    struct dirent entry;
    while (getdents(fd, &entry, sizeof(entry)) > 0) {
        char *name = entry.d_name;
        if (programs) {
            int length = strlen(name);
            /* Native ext2 uses file type 1, other filesystems may use DT_REG. */
            if (entry.d_type != 1 && entry.d_type != 8) continue;
            if (length > 4 && !strcmp(name + length - 4, ".elf") && !strchr(prefix, '.'))
                name[length - 4] = '\0';
        }
        match_name(match, prefix, name);
    }
    close(fd);
}

static int complete_word(char *line, int pos, int length) {
    int start = pos;
    while (start && !strchr(" \t|;&<>", line[start - 1])) start--;
    if (start == pos) return 0;
    int before = start;
    while (before && line[before - 1] == ' ') before--;
    int program = !before || strchr("|;&", line[before - 1]);
    int base = pos;
    while (base > start && line[base - 1] != '/') base--;
    if (base == pos) return 0;
    char match[256] = "";
    char saved = line[pos];
    line[pos] = '\0';
    if (program && base == start) {
        for (int index = 0; builtins[index]; index++)
            match_name(match, line + base, builtins[index]);
        const char *path = variable("PATH");
        char dir[256];
        while (path) {
            path = next_directory(path, dir, sizeof(dir));
            match_directory(match, dir, line + base, 1);
        }
    } else if (base > start) {
        char dir[LINE_BUF];
        memcpy(dir, line + start, base - start);
        dir[base - start] = '\0';
        match_directory(match, dir, line + base, 0);
    } else match_directory(match, ".", line + base, 0);
    line[pos] = saved;
    int extra = strlen(match) - (pos - base);
    if (extra <= 0 || length + extra >= LINE_BUF) return 0;
    memmove(line + pos + extra, line + pos, length - pos + 1);
    memcpy(line + pos, match + (pos - base), extra);
    return extra;
}

static int edit_line(char *line, int continuation) {
    static char draft[LINE_BUF];
    int length = 0, pos = 0, selected = history_count, draft_pos = 0;
    line[0] = '\0';
    write(1, continuation ? "> " : "$ ", 2);
    for (;;) {
        char ch;
        if (read(0, &ch, 1) != 1) return 0;
        if (ch == '\n' || ch == '\r' || ch == 3 || (ch == 4 && !length)) {
            repeat_char(0x18, length - pos);
            if (ch == 3) { puts("^C"); return -1; }
            putchar('\n');
            return ch != 4;
        }
        if (ch == 0x13 || ch == 1) {
            int move = ch == 1 ? pos : (pos > 0);
            repeat_char(0x7f, move);
            pos -= move;
        } else if (ch == 0x14 || ch == 5) {
            int move = ch == 5 ? length - pos : (pos < length);
            repeat_char(0x18, move);
            pos += move;
        } else if (ch == 0x11 || ch == 0x12 || ch == 0x15) {
            if (ch == 0x15) {
                selected = history_count;
                draft[0] = '\0';
                draft_pos = 0;
            } else {
                int next = selected + (ch == 0x11 ? -1 : 1);
                if (next < 0 || next > history_count) continue;
                if (selected == history_count) { strcpy(draft, line); draft_pos = pos; }
                selected = next;
            }
            repeat_char(0x7f, pos);
            strcpy(line, selected == history_count ? draft : history[selected]);
            int previous = length;
            length = strlen(line);
            pos = selected == history_count ? draft_pos : length;
            redraw(line, 0, pos, length, previous);
        } else if (ch == '\b' || ch == 127 || ch == 4) {
            if (ch == 4) {
                if (pos == length) continue;
            } else {
                if (!pos) continue;
                pos--;
                putchar(0x7f);
            }
            memmove(line + pos, line + pos + 1, length - pos);
            length--;
            redraw(line, pos, pos, length, length + 1);
        } else if (ch == '\t') {
            int extra = complete_word(line, pos, length);
            if (!extra) continue;
            redraw(line, pos, pos + extra, length + extra, length);
            pos += extra;
            length += extra;
        } else if (ch >= ' ' && ch <= '~' && length < LINE_BUF - 1) {
            memmove(line + pos + 1, line + pos, length - pos + 1);
            line[pos++] = ch;
            length++;
            redraw(line, pos - 1, pos, length, length - 1);
        }
    }
}

#endif

#ifndef DESKTOP_APPS_H
#define DESKTOP_APPS_H

#include "desktop_draw.h"
#include "sysinfo_lib.h"

enum { WIN_WIDTH = 464, WIN_HEIGHT = 312, TITLE = 36, ROWS = 8, COLS = 52 };
enum { INK = 0x24253f, MUTED = 0x555f81, ACCENT = 0x5944ab, PAPER = 0xf4f3ff, WHITE = 0xffffff };

static void button(int xpos, int ypos, int width, const char *label, uint32_t color) {
    panel(xpos, ypos, width, 26, color);
    center(xpos + width / 2, ypos + 9, label, 1, WHITE);
}

static void short_text(int xpos, int ypos, const char *str, int limit, uint32_t color) {
    char label[COLS + 1];
    strncpy(label, str, limit);
    label[limit] = 0;
    if (strlen(str) > limit) strcpy(label + limit - 3, "...");
    text(xpos, ypos, label, 1, color);
}

static int draw_lines(int xpos, int ypos, const char *content, int editing) {
    int col = 0, row = 0;
    for (; *content; content++) {
        if (*content != '\n') {
            if (editing >= 0) {
                char glyph[] = {*content == '\t' ? ' ' : *content, 0};
                text(xpos + col * 8, ypos + row * 16, glyph, 1, INK);
            }
            col++;
        }
        if (*content == '\n' || col == COLS) {
            col = 0;
            if (++row == 11) return 0;
        }
    }
    if (editing == 1) fill(xpos + col * 8, ypos + row * 16, 2, 10, ACCENT);
    return 1;
}

static char directory[256] = "/", names[ROWS][256], preview[1025];
static int page, selected, count, more, showing;
static int folders[ROWS];
static const char *file_status;

static int entry_path(char *path, int index) {
    int length = strlen(directory);
    if (length + (length > 1) + strlen(names[index]) >= 256) return 0;
    strcpy(path, directory);
    if (length > 1) path[length++] = '/';
    strcpy(path + length, names[index]);
    return 1;
}

static void read_directory(void) {
    selected = count = more = showing = 0;
    file_status = "Cannot read folder";
    int descriptor = sys_open(directory, O_RDONLY);
    if (descriptor < 0) return;
    struct dirent entry;
    int skip = page * ROWS;
    while (sys_getdents(descriptor, &entry, sizeof(entry)) > 0) {
        if (!strcmp(entry.d_name, ".") || !strcmp(entry.d_name, "..")) continue;
        if (skip) { skip--; continue; }
        if (count == ROWS) { more = 1; break; }
        strcpy(names[count], entry.d_name);
        char path[256];
        struct stat info;
        folders[count] = entry_path(path, count) && !sys_stat(path, &info) &&
                         (info.st_mode & 0170000) == 0040000;
        count++;
    }
    sys_close(descriptor);
    file_status = count ? "Up/Down  Enter  Backspace" : "Empty folder";
}

static void files_back(void) {
    if (showing) {
        showing = 0;
        file_status = "Up/Down  Enter  Backspace";
        return;
    }
    int end = strlen(directory);
    while (end > 1 && directory[end - 1] != '/') end--;
    directory[end > 1 ? end - 1 : 1] = 0;
    page = 0;
    read_directory();
}

static void files_open(void) {
    if (showing || !count) return;
    char path[256];
    struct stat info;
    file_status = "Cannot open entry";
    if (!entry_path(path, selected) || sys_stat(path, &info)) return;
    if (folders[selected]) {
        strcpy(directory, path);
        page = 0;
        read_directory();
        return;
    }
    file_status = "No text preview";
    if ((info.st_mode & 0170000) != 0100000 || !strncmp(path, "/dev/", 5)) return;
    int descriptor = sys_open(path, O_RDONLY);
    if (descriptor < 0) return;
    int length = sys_read(descriptor, preview, sizeof(preview) - 1);
    sys_close(descriptor);
    if (length < 0) return;
    for (int index = 0; index < length; index++) {
        if (preview[index] == '\r') preview[index] = ' ';
        if (preview[index] < ' ' && preview[index] != '\n' && preview[index] != '\t') return;
    }
    preview[length] = 0;
    showing = 1;
    file_status = length ? "Text preview  |  Backspace to return" : "Empty file";
}

static void files_page(int step) {
    if (showing || (step < 0 ? !page : !more)) return;
    page += step;
    read_directory();
}

static void draw_files(int xpos, int ypos) {
    button(xpos + 12, ypos + 43, 60, "< Back", ACCENT);
    short_text(xpos + 84, ypos + 52, showing ? names[selected] : directory, 45, INK);
    fill(xpos + 12, ypos + 76, 440, 192, WHITE);
    if (showing) {
        draw_lines(xpos + 24, ypos + 84, preview, 0);
    } else {
        for (int index = 0; index < count; index++) {
            int line = ypos + 76 + index * 24;
            if (selected == index) fill(xpos + 12, line, 440, 24, 0xdcd8ff);
            fill(xpos + 23, line + 7, 12, 10, folders[index] ? 0xe59b36 : 0x8982bd);
            if (folders[index]) fill(xpos + 23, line + 5, 6, 3, 0xe59b36);
            short_text(xpos + 46, line + 8, names[index], 48, INK);
        }
        if (page) button(xpos + 322, ypos + 276, 60, "< Prev", MUTED);
        if (more) button(xpos + 392, ypos + 276, 60, "Next >", MUTED);
    }
    text(xpos + 16, ypos + 285, file_status, 1, MUTED);
}

#define NOTE_PATH "/tmp/notes.txt"
static char note[COLS * 11 + 1];
static int note_length, modified;
static const char *note_status = "Ctrl+S to save";

static void load_note(void) {
    if (modified) return;
    struct stat info;
    note_length = 0;
    note[0] = 0;
    if (sys_stat(NOTE_PATH, &info)) return;
    int length = si_readfile(NOTE_PATH, note, sizeof(note));
    if (length < 0 || strlen(note) != length || !draw_lines(0, 0, note, -1)) {
        note_length = -1;
        note[0] = 0;
        note_status = "Cannot load file - editing disabled";
    } else {
        note_length = length;
        note_status = "Ctrl+S to save";
    }
}

static int save_note(void) {
    if (!modified) return 1;
    int descriptor = sys_open(NOTE_PATH, O_WRONLY | O_CREAT | O_TRUNC);
    int success = descriptor >= 0 && !si_write(descriptor, note, note_length);
    if (descriptor >= 0) sys_close(descriptor);
    if (success) modified = 0;
    note_status = success ? "Saved until reboot" : "Save failed";
    return success;
}

static void edit_note(int key) {
    if (note_length < 0) return;
    if (key == 19) { save_note(); return; }
    if (key == '\b' && note_length) note[--note_length] = 0;
    else if (key == '\n' || (key >= 32 && key <= 126)) {
        note[note_length++] = key;
        note[note_length] = 0;
        if (!draw_lines(0, 0, note, -1)) {
            note[--note_length] = 0;
            note_status = "Page full";
            return;
        }
    } else return;
    modified = 1;
    note_status = "Unsaved  |  Ctrl+S to save";
}

static void draw_note(int xpos, int ypos, int active) {
    text(xpos + 20, ypos + 53, NOTE_PATH, 1, MUTED);
    button(xpos + 368, ypos + 44, 80, "Save", ACCENT);
    fill(xpos + 12, ypos + 78, 440, 192, 0xfffbe1);
    draw_lines(xpos + 24, ypos + 90, note, active && note_length >= 0);
    text(xpos + 16, ypos + 286, note_status, 1, MUTED);
}

static char version[64], uptime[32], memory[512];
static uint32_t total_kb, used_kb;

static void refresh_system(void) {
    if (si_readfile("/proc/version", version, sizeof(version)) < 0) strcpy(version, "Unknown OS");
    if (si_readfile("/proc/uptime", uptime, sizeof(uptime)) < 0) strcpy(uptime, "?");
    if (strchr(version, '\n')) *strchr(version, '\n') = 0;
    if (strchr(uptime, '\n')) *strchr(uptime, '\n') = 0;
    if (si_readfile("/proc/meminfo", memory, sizeof(memory)) < 0 ||
        si_field(memory, "MemTotal:", &total_kb) || si_field(memory, "MemUsed:", &used_kb)) {
        total_kb = 0;
        strcpy(memory, "Memory unavailable");
    }
}

static void draw_system(int xpos, int ypos) {
    text(xpos + 24, ypos + 62, version, 2, INK);
    text(xpos + 24, ypos + 98, "Uptime (seconds)", 1, MUTED);
    text(xpos + 176, ypos + 98, uptime, 1, ACCENT);
    fill(xpos + 24, ypos + 125, 416, 10, 0xdcd8ff);
    if (total_kb) fill(xpos + 24, ypos + 125, 416 * used_kb / total_kb, 10, ACCENT);
    draw_lines(xpos + 24, ypos + 148, memory, 0);
    button(xpos + 344, ypos + 276, 104, "Refresh (R)", ACCENT);
}

#endif

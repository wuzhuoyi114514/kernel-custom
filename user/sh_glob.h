#ifndef SH_GLOB_H
#define SH_GLOB_H

static int special(const char *pattern, char ch) {
    return *pattern == ch && literal[pattern - words] != 1;
}

#include "glob_match.h"

static int glob_field(struct command *cmd, char *field) {
    char *base = field;
    int wildcard = 0;
    for (char *cursor = field; *cursor; cursor++) {
        if (*cursor == '/') { base = cursor + 1; wildcard = 0; }
        else if (literal[cursor - words] != 1 && strchr("*?[", *cursor)) wildcard = 1;
    }
    int first = cmd->argc;
    if (wildcard) {
        char saved = *base;
        *base = '\0';
        int fd = open(base == field ? "." : field, O_RDONLY);
        *base = saved;
        if (fd >= 0) {
            struct dirent entry;
            while (getdents(fd, &entry, sizeof(entry)) > 0) {
                if (*entry.d_name == '.' && *base != '.') continue;
                if (!glob_match(base, entry.d_name)) continue;
                unsigned prefix = base - field;
                unsigned size = prefix + strlen(entry.d_name) + 1;
                if (cmd->argc == MAX_ARGS || size > sizeof(words) - used) {
                    close(fd);
                    return -1;
                }
                char *path = words + used;
                used += size;
                memcpy(path, field, prefix);
                strcpy(path + prefix, entry.d_name);
                int place = cmd->argc++;
                while (place > first && strcmp(cmd->argv[place - 1], path) > 0) {
                    cmd->argv[place] = cmd->argv[place - 1];
                    place--;
                }
                cmd->argv[place] = path;
            }
            close(fd);
        }
    }
    if (cmd->argc == first) cmd->argv[cmd->argc++] = field;
    return 0;
}

#endif

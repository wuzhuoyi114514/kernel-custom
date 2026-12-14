#ifndef SH_GLOB_H
#define SH_GLOB_H

static int special(const char *pattern, char ch) {
    return *pattern == ch && literal[pattern - words] != 1;
}

static int match_class(const char **pattern, char value) {
    const char *cursor = *pattern + 1;
    int invert = special(cursor, '!') || special(cursor, '^');
    cursor += invert;
    int found = 0;
    const char *start = cursor;
    while (*cursor && (cursor == start || !special(cursor, ']'))) {
        char low = *cursor++, high = low;
        if (special(cursor, '-') && cursor[1] && !special(cursor + 1, ']')) {
            high = cursor[1];
            cursor += 2;
        }
        if (low <= value && value <= high) found = 1;
    }
    if (!*cursor) { (*pattern)++; return value == '['; }
    *pattern = cursor + 1;
    return found != invert;
}

static int glob_match(const char *pattern, const char *name) {
    const char *star = NULL, *retry = NULL;
    while (*name) {
        if (special(pattern, '*')) {
            star = ++pattern;
            retry = name;
            continue;
        }
        int match;
        if (special(pattern, '[')) match = match_class(&pattern, *name);
        else {
            match = special(pattern, '?') || *pattern == *name;
            if (match) pattern++;
        }
        if (match) name++;
        else if (star) { pattern = star; name = ++retry; }
        else return 0;
    }
    while (special(pattern, '*')) pattern++;
    return !*pattern;
}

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

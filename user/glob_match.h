#ifndef GLOB_MATCH_H
#define GLOB_MATCH_H

/* The caller defines special() so the shell can respect quoted wildcards. */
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

#endif

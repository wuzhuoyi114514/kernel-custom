#ifndef SH_MATH_H
#define SH_MATH_H

static int integer(const char *text, int *result) {
    int negative = *text == '-';
    if (negative || *text == '+') text++;
    if (!*text) return -1;
    unsigned value = 0;
    while (*text) {
        if (*text < '0' || *text > '9') return -1;
        value = value * 10 + (*text++ - '0');
    }
    *result = negative ? 0u - value : value;
    return 0;
}

static const char *math_space(const char *cursor) {
    while (*cursor == ' ' || *cursor == '\t') cursor++;
    return cursor;
}

static int expression(const char **input, int minimum, int depth, int *result, int expand) {
    if (depth >= 16) return -1;
    const char *cursor = math_space(*input);
    int value = 0;
    if (*cursor == '(') {
        cursor++;
        if (expression(&cursor, 1, depth + 1, &value, expand) || *cursor++ != ')') return -1;
    } else if (*cursor == '-' || *cursor == '+') {
        char sign = *cursor++;
        if (expression(&cursor, 3, depth + 1, &value, expand)) return -1;
        if (sign == '-') value = 0u - (unsigned)value;
    } else if (*cursor >= '0' && *cursor <= '9') {
        do { value = (unsigned)value * 10 + (*cursor++ - '0'); } while (*cursor >= '0' && *cursor <= '9');
    } else {
        if (*cursor == '$') cursor++;
        if (!name_start(*cursor)) return -1;
        char name[64];
        int length = 0;
        while (name_char(*cursor)) {
            if (length == 63) return -1;
            name[length++] = *cursor++;
        }
        name[length] = '\0';
        if (expand) {
            const char *text = variable(name);
            if (*text && integer(text, &value)) return -1;
        }
    }
    for (;;) {
        cursor = math_space(cursor);
        char op = *cursor;
        int priority = op == '+' || op == '-' ? 1 : op == '*' || op == '/' || op == '%' ? 2 : 0;
        if (priority < minimum) break;
        cursor++;
        int right;
        if (expression(&cursor, priority + 1, depth + 1, &right, expand)) return -1;
        if (!expand) continue;
        if (op == '+') value = (unsigned)value + right;
        else if (op == '-') value = (unsigned)value - right;
        else if (op == '*') value = (unsigned)value * right;
        else if (!right || (value == INT32_MIN && right == -1)) return -1;
        else value = op == '/' ? value / right : value % right;
    }
    *input = cursor;
    *result = value;
    return 0;
}

static int arithmetic(const char **input, int expand) {
    const char *cursor = *input + 2;
    int value;
    if (expression(&cursor, 1, 0, &value, expand) || cursor[0] != ')' || cursor[1] != ')') return -1;
    *input = cursor + 2;
    if (!expand) return 0;
    const char *digits = decimal(value < 0 ? 0u - (unsigned)value : (unsigned)value);
    unsigned count = strlen(digits);
    if (count + (value < 0) >= sizeof(words) - used) return -1;
    if (value < 0) words[used++] = '-';
    memcpy(words + used, digits, count);
    used += count;
    return 0;
}

#endif

#ifndef SH_BUILTINS_H
#define SH_BUILTINS_H

static int loop_depth, loop_action;
#define MAX_CALLS 6
#define MAX_FUNCTIONS 16
static int call_depth, returning;
static struct shell_function {
    char name[64], body[2048];
    int active;
} functions[MAX_FUNCTIONS];

static struct shell_function *find_function(const char *name) {
    for (int index = 0; index < MAX_FUNCTIONS; index++)
        if (*functions[index].name && !strcmp(functions[index].name, name)) return &functions[index];
    return NULL;
}

static int set_arguments(int count, char **args) {
    static char storage[MAX_CALLS + 1][sizeof(words)], copy[sizeof(words)];
    static char *entries[MAX_CALLS + 1][MAX_ARGS + 1];
    unsigned size = 0;
    for (int index = 0; index < count; index++) size += strlen(args[index]) + 1;
    if (size > sizeof(storage[0])) return error("set", "arguments too long");
    char *dest = copy;
    for (int index = 0; index < count; index++) {
        strcpy(dest, args[index]);
        dest += strlen(dest) + 1;
    }
    dest = memcpy(storage[call_depth], copy, size);
    positional = entries[call_depth];
    for (int index = 0; index < count; index++) {
        positional[index] = dest;
        dest += strlen(dest) + 1;
    }
    positional[count] = NULL;
    positional_count = count;
    return 0;
}

static int call_function(struct shell_function *function, struct command *cmd) {
    if (call_depth >= MAX_CALLS) return error(function->name, "recursion limit");
    char **saved_args = positional;
    int saved_count = positional_count;
    call_depth++;
    function->active++;
    int status = set_arguments(cmd->argc - 1, cmd->argv + 1);
    if (!status) status = run_line(function->body);
    function->active--;
    call_depth--;
    returning = 0;
    positional = saved_args;
    positional_count = saved_count;
    return status;
}

static int test_args(int count, char **args) {
    int negate = 0;
    while (count > 1 && !strcmp(*args, "!")) { negate ^= 1; args++; count--; }
    int result = 0;
    if (count == 1) result = *args[0] != '\0';
    else if (count == 2) {
        const char *flag = args[0];
        if (!strcmp(flag, "-n")) result = *args[1] != '\0';
        else if (!strcmp(flag, "-z")) result = *args[1] == '\0';
        else if (flag[0] == '-' && flag[1] && !flag[2] && strchr("efds", flag[1])) {
            struct stat info;
            if (!sys_stat(args[1], &info)) {
                int type = info.st_mode & 0170000;
                result = flag[1] == 'e' || (flag[1] == 'd' && type == 0040000) ||
                         (flag[1] == 'f' && type == 0100000) || (flag[1] == 's' && info.st_size);
            }
        } else return 2;
    } else if (count == 3) {
        const char *op = args[1];
        if (!strcmp(op, "=") || !strcmp(op, "==")) result = !strcmp(args[0], args[2]);
        else if (!strcmp(op, "!=")) result = strcmp(args[0], args[2]) != 0;
        else {
            int left, right;
            if (integer(args[0], &left) || integer(args[2], &right)) return 2;
            if (!strcmp(op, "-eq")) result = left == right;
            else if (!strcmp(op, "-ne")) result = left != right;
            else if (!strcmp(op, "-lt")) result = left < right;
            else if (!strcmp(op, "-le")) result = left <= right;
            else if (!strcmp(op, "-gt")) result = left > right;
            else if (!strcmp(op, "-ge")) result = left >= right;
            else return 2;
        }
    } else if (count) return 2;
    return result == negate;
}

static int format_output(int argc, char **args) {
    if (argc < 2) return error("printf", "missing format");
    int index = 2;
    do {
        int before = index;
        for (const char *cursor = args[1]; *cursor; cursor++) {
            char ch = *cursor;
            if (ch == '\\' && cursor[1]) {
                ch = *++cursor;
                if (ch == 'n') ch = '\n';
                else if (ch == 't') ch = '\t';
                else if (ch == 'r') ch = '\r';
                else if (ch != '\\' && putchar('\\') == EOF) return 1;
            } else if (ch == '%') {
                ch = *++cursor;
                if (!ch || !strchr("%scd", ch)) return error("printf", "unsupported format");
                if (ch != '%') {
                    const char *arg = index < argc ? args[index++] : "";
                    if (ch == 'c') ch = *arg;
                    else {
                        if (ch == 'd') {
                            int value = 0;
                            if (*arg && integer(arg, &value)) return error(arg, "expected integer");
                            if (value < 0 && putchar('-') == EOF) return 1;
                            arg = decimal(value < 0 ? 0u - (unsigned)value : (unsigned)value);
                        }
                        if (put_text(1, arg, strlen(arg))) return 1;
                        continue;
                    }
                }
            }
            if (putchar(ch) == EOF) return 1;
        }
        if (index == before) break;
    } while (index < argc);
    return 0;
}

static int read_values(int argc, char **args) {
    int first = argc > 1 && !strcmp(args[1], "-r") ? 2 : 1;
    char line[LINE_BUF];
    int size = 0, done = 0;
    if (sys_isatty(0)) {
        size = read(0, line, sizeof(line) - 1);
        if (size == -2) { interrupted = 1; return 130; }
        if (size <= 0) return 1;
        if (line[size - 1] == '\n') { size--; done = 1; }
    } else {
        char ch;
        while (read(0, &ch, 1) == 1) {
            if (ch == '\n') { done = 1; break; }
            if (size >= LINE_BUF - 1) return error("read", "line too long");
            line[size++] = ch;
        }
    }
    line[size] = '\0';
    if (first >= argc) return assign_value("REPLY", line, LOCAL) || !done;
    while (size && (line[size - 1] == ' ' || line[size - 1] == '\t')) line[--size] = '\0';
    char *cursor = line;
    for (int index = first; index < argc; index++) {
        while (*cursor == ' ' || *cursor == '\t') cursor++;
        char *start = cursor;
        if (index + 1 < argc) {
            while (*cursor && *cursor != ' ' && *cursor != '\t') cursor++;
            if (*cursor) *cursor++ = '\0';
        }
        if (assign_value(args[index], start, LOCAL)) return 1;
    }
    return !done;
}

#endif

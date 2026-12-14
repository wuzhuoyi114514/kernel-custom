#ifndef SH_FLOW_H
#define SH_FLOW_H

#define FLOW_DEPTH 8
#define SCRIPT_BUF 8192

static struct pipeline pipeline;
static int flow_depth;

static int keyword(const char *cursor, const char *word) {
    int length = strlen(word);
    return !strncmp(cursor, word, length) && (!cursor[length] || strchr(" \t\n;|&<>()", cursor[length]));
}

static int consume(const char **input, const char *word) {
    if (!keyword(*input, word)) return 0;
    *input = skip_spaces(*input + strlen(word));
    return 1;
}

static int boundary(const char *cursor) {
    return *cursor == ')' || !strncmp(cursor, ";;", 2) || keyword(cursor, "esac") ||
           keyword(cursor, "then") || keyword(cursor, "elif") || keyword(cursor, "else") ||
           keyword(cursor, "fi") || keyword(cursor, "do") || keyword(cursor, "done") || keyword(cursor, "}");
}

static const char *run_list(const char **input, int execute, int depth);

static int loop_interrupted(void) {
    if (!interrupted && foreground && sys_tty_interrupt()) {
        put_text(2, "^C\n", 3);
        interrupted = 1;
    }
    if (interrupted) last_status = 130;
    return interrupted;
}

static const char *run_if(const char **input, int execute, int depth) {
    int status = 0, taken = 0;
    do {
        const char *problem = run_list(input, execute && !taken, depth);
        if (problem) return problem;
        if (!consume(input, "then")) return **input ? "expected then" : incomplete;
        int selected = execute && !taken && last_status == 0;
        problem = run_list(input, selected, depth);
        if (problem) return problem;
        if (selected) { taken = 1; status = last_status; }
    } while (consume(input, "elif"));
    if (consume(input, "else")) {
        const char *problem = run_list(input, execute && !taken, depth);
        if (problem) return problem;
        if (!taken) status = last_status;
    }
    if (!consume(input, "fi")) return **input ? "expected fi" : incomplete;
    if (execute && !exiting && !returning && !interrupted) last_status = status;
    return NULL;
}

static const char *run_loop(const char **input, int execute, int depth, int until) {
    const char *start = *input;
    int status = 0;
    for (;;) {
        *input = start;
        const char *problem = run_list(input, execute, depth);
        if (problem) return problem;
        if (!consume(input, "do")) return **input ? "expected do" : incomplete;
        int iterate = execute && !exiting && !returning && !loop_interrupted() && ((last_status != 0) == until);
        loop_depth++;
        problem = run_list(input, iterate, depth);
        loop_depth--;
        if (problem) return problem;
        if (!consume(input, "done")) return **input ? "expected done" : incomplete;
        if (!iterate) break;
        status = last_status;
        int stop = loop_action == 1 || exiting || returning || interrupted;
        loop_action = 0;
        if (stop) break;
    }
    if (execute && !exiting && !returning && !interrupted) last_status = status;
    return NULL;
}

static const char *run_for(const char **input, int execute, int depth) {
    static char values[FLOW_DEPTH][sizeof(words)];
    *input = skip_lines(*input);
    const char *start = *input;
    if (!name_start(*start)) return *start ? "expected loop variable" : incomplete;
    while (name_char(**input)) (*input)++;
    char name[64];
    unsigned length = *input - start;
    if (length >= sizeof(name) || (**input && !strchr(" \t\n;", **input))) return "invalid loop variable";
    memcpy(name, start, length);
    name[length] = '\0';
    *input = skip_spaces(*input);
    char *items[MAX_ARGS];
    int count = 0;
    *input = skip_lines(*input);
    if (keyword(*input, "in")) {
        const char *problem = parse_pipeline(input, &pipeline, execute);
        if (problem) return problem;
        struct command *header = pipeline.commands;
        if (pipeline.count != 1 || header->redirects || pipeline.next != SEQUENCE)
            return !**input && pipeline.next == END ? incomplete : "invalid for list";
        count = header->argc - 1;
        for (int index = 0; index < count; index++) items[index] = header->argv[index + 1];
    } else {
        if (**input == ';' || **input == '\n') *input = skip_lines(*input + 1);
        if (positional_count > MAX_ARGS) return "too many loop values";
        for (int index = 0; index < positional_count; index++) items[count++] = positional[index];
    }
    if (!consume(input, "do")) return **input ? "expected do" : incomplete;
    unsigned offset = 0;
    for (int index = 0; execute && index < count; index++) {
        unsigned size = strlen(items[index]) + 1;
        if (offset + size > sizeof(words)) return "loop values too long";
        items[index] = memcpy(values[depth - 1] + offset, items[index], size);
        offset += size;
    }
    const char *body = *input;
    if (!execute || !count) {
        const char *problem = run_list(input, 0, depth);
        if (problem) return problem;
        if (execute) last_status = 0;
    } else {
        for (int index = 0; index < count; index++) {
            if (assign_value(name, items[index], LOCAL)) return "cannot set loop variable";
            *input = body;
            loop_depth++;
            const char *problem = run_list(input, 1, depth);
            loop_depth--;
            if (problem) return problem;
            int stop = loop_action == 1 || exiting || returning || loop_interrupted();
            loop_action = 0;
            if (stop) break;
        }
    }
    if (!consume(input, "done")) return **input ? "expected done" : incomplete;
    return NULL;
}

static const char *run_case(const char **input, int execute, int depth) {
    static char subjects[FLOW_DEPTH][sizeof(words)];
    int quoted, taken = 0, status = 0;
    *input = skip_lines(*input);
    if (!**input) return incomplete;
    used = 0;
    char *subject = read_word(input, execute, &quoted);
    if (!subject) return unfinished_word ? incomplete : "expected case word";
    if (execute) strcpy(subjects[depth - 1], subject);
    *input = skip_lines(*input);
    if (!consume(input, "in")) return **input ? "expected in" : incomplete;
    *input = skip_lines(*input);
    while (!consume(input, "esac")) {
        if (**input == '(') *input = skip_spaces(*input + 1);
        int matched = 0;
        for (;;) {
            if (!**input) return incomplete;
            used = 0;
            int expand = execute && !taken && !matched;
            char *pattern = read_word(input, expand, &quoted);
            if (!pattern) return unfinished_word ? incomplete : "expected case pattern";
            if (expand && glob_match(pattern, subjects[depth - 1])) matched = 1;
            *input = skip_spaces(*input);
            if (**input != '|') break;
            *input = skip_spaces(*input + 1);
        }
        if (**input != ')') return **input ? "expected )" : incomplete;
        *input = skip_lines(*input + 1);
        if (strncmp(*input, ";;", 2) && !keyword(*input, "esac")) {
            const char *problem = run_list(input, matched, depth);
            if (problem) return problem;
            if (matched) status = last_status;
        }
        if (matched) taken = 1;
        if (!strncmp(*input, ";;", 2)) *input = skip_lines(*input + 2);
        else if (!keyword(*input, "esac")) return **input ? "expected ;;" : incomplete;
    }
    if (execute && !interrupted && !exiting && !returning) last_status = status;
    return NULL;
}

static const char *run_subshell(const char **input, int execute, int depth) {
    *input = skip_lines(*input + 1);
    if (execute) {
        int pid = fork();
        if (pid < 0) { last_status = error("sh", "cannot fork subshell"); return NULL; }
        if (pid) {
            int status;
            last_status = waitpid(pid, &status, 0) == pid ? status : 1;
            return NULL;
        }
        interactive = job_count = loop_depth = loop_action = 0;
    }
    const char *problem = run_list(input, execute, depth);
    if (execute) {
        if (problem) error("sh", problem);
        exit(problem ? 2 : last_status);
    }
    if (problem) return problem;
    if (**input != ')') return **input ? "expected )" : incomplete;
    *input = skip_spaces(*input + 1);
    return NULL;
}

static const char *function_header(const char *cursor) {
    if (!name_start(*cursor)) return NULL;
    while (name_char(*cursor)) cursor++;
    cursor = skip_spaces(cursor);
    if (*cursor != '(') return NULL;
    cursor = skip_spaces(cursor + 1);
    return *cursor == ')' ? skip_lines(cursor + 1) : NULL;
}

static const char *run_block(const char **input, int execute, int depth) {
    if (**input == '(') return run_subshell(input, execute, depth);
    if (consume(input, "case")) return run_case(input, execute, depth);
    if (consume(input, "if")) return run_if(input, execute, depth);
    if (consume(input, "while")) return run_loop(input, execute, depth, 0);
    if (consume(input, "until")) return run_loop(input, execute, depth, 1);
    if (consume(input, "for")) return run_for(input, execute, depth);
    const char *start = *input;
    const char *header = function_header(start);
    if (header) *input = header;
    if (!consume(input, "{")) return **input ? "expected {" : incomplete;
    const char *body = *input;
    const char *problem = run_list(input, execute && !header, depth);
    if (problem) return problem;
    unsigned size = *input - body;
    if (!consume(input, "}")) return **input ? "expected }" : incomplete;
    if (!header || !execute) return NULL;
    const char *end = start;
    while (name_char(*end)) end++;
    char name[64];
    if ((unsigned)(end - start) >= sizeof(name) || size >= sizeof(functions[0].body)) return "function too long";
    memcpy(name, start, end - start);
    name[end - start] = '\0';
    struct shell_function *function = find_function(name);
    for (int index = 0; !function && index < MAX_FUNCTIONS; index++)
        if (!functions[index].name[0]) function = &functions[index];
    if (!function || function->active) return "cannot define function";
    strcpy(function->name, name);
    memcpy(function->body, body, size);
    function->body[size] = '\0';
    last_status = 0;
    return NULL;
}

static const char *run_list(const char **input, int execute, int depth) {
    if (depth > FLOW_DEPTH) return "too many nested blocks";
    *input = skip_lines(*input);
    enum operator previous = SEQUENCE;
    int any = 0;
    while (**input && !boundary(*input)) {
        any = 1;
        int run = execute && !exiting && !returning && !interrupted && !loop_action && !(previous == AND && last_status) &&
                  !(previous == OR && !last_status);
        int negate = consume(input, "!");
        const char *problem;
        if (**input == '(' || keyword(*input, "case") || keyword(*input, "if") ||
            keyword(*input, "while") || keyword(*input, "until") ||
            keyword(*input, "for") || keyword(*input, "{") || function_header(*input)) {
            if (depth >= FLOW_DEPTH) return "too many nested blocks";
            const char *block = *input;
            problem = run_block(input, 0, depth + 1);
            if (problem) return problem;
            const char *after = *input;
            previous = read_operator(&after);
            int redirects = previous >= INPUT;
            if (redirects) {
                problem = parse_pipeline(input, &pipeline, run);
                if (problem) return problem;
                if (pipeline.count != 1 || pipeline.commands->argc) return "invalid block redirection";
                previous = pipeline.next;
            } else *input = skip_lines(after);
            if (previous != END && previous != SEQUENCE && previous != AND && previous != OR)
                return "expected command separator";
            if (run) {
                if (redirects && push_redirects(pipeline.commands)) last_status = 1;
                else {
                    problem = run_block(&block, 1, depth + 1);
                    if (redirects) restore_fds(3);
                    if (problem) return problem;
                }
            }
        } else {
            problem = parse_pipeline(input, &pipeline, run);
            if (problem) return !strcmp(problem, "unfinished pipeline") ? incomplete : problem;
            previous = pipeline.next;
            if (run) {
                check_jobs(0, 0);
                int saved_depth = flow_depth;
                flow_depth = depth;
                last_status = run_pipeline(&pipeline);
                flow_depth = saved_depth;
            }
        }
        if (run && negate && !exiting && !returning && !interrupted) last_status = !last_status;
    }
    if (previous == AND || previous == OR) return **input ? "missing command" : incomplete;
    if (!any && depth) return **input ? "empty command list" : incomplete;
    return NULL;
}

static const char *process_line(const char *line, int execute) {
    const char *cursor = skip_lines(line);
    const char *problem = run_list(&cursor, execute, flow_depth);
    if (problem) return problem;
    return *cursor ? "unexpected keyword" : NULL;
}

static int run_line(const char *line) {
    const char *problem = process_line(line, 0);
    if (!problem) problem = process_line(line, 1);
    if (problem) { error("syntax error", problem); last_status = 2; }
    return last_status;
}

static void run_stream(int fd, char *line) {
    static char script[SCRIPT_BUF];
    int length = 0;
    while (!exiting) {
        int eof = 0;
        if (interactive) {
            int result = edit_line(line, length != 0);
            if (result < 0) { last_status = 130; length = 0; continue; }
            eof = !result;
            if (!eof) remember(line);
        } else {
            int size = 0;
            for (;;) {
                char ch;
                int count = read(fd, &ch, 1);
                if (count < 0) { last_status = error(script_name, "read failed"); return; }
                if (!count || ch == '\n') { eof = !count; break; }
                if (ch == '\r') continue;
                if (!ch || size == LINE_BUF - 1) { last_status = error(script_name, "invalid script line"); return; }
                line[size++] = ch;
            }
            line[size] = '\0';
        }
        int size = strlen(line);
        if (length + size + 2 > SCRIPT_BUF) {
            last_status = error("sh", "command too long");
            if (!interactive) return;
            length = 0;
            continue;
        }
        memcpy(script + length, line, size + 1);
        length += size;
        const char *problem = process_line(script, 0);
        if (!eof && problem == incomplete) { script[length++] = '\n'; continue; }
        if (!problem) problem = process_line(script, 1);
        if (problem) {
            error("syntax error", problem);
            last_status = 2;
            if (!interactive) return;
        }
        if (eof || (!interactive && interrupted)) return;
        interrupted = 0;
        length = 0;
    }
}

#endif

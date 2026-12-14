#ifndef SH_PARSE_H
#define SH_PARSE_H

#include <string.h>

#define LINE_BUF 1024
#define MAX_ARGS 64
#define MAX_CMDS 15
#define MAX_REDIR 16

enum operator { END, WORD, PIPE, BACKGROUND, SEQUENCE, AND, OR, INPUT, OUTPUT, APPEND, ERROR_OUT, ERROR_APPEND, DUP_OUT, DUP_ERR };

struct redirection {
    enum operator op;
    char *path;
};

struct command {
    int argc, redirects, assignments, expansion_status;
    char *argv[MAX_ARGS + 1];
    struct redirection redirect[MAX_REDIR];
};

struct pipeline {
    int count;
    enum operator next;
    struct command commands[MAX_CMDS];
};

static const char *variable(const char *name);
static const char *decimal(unsigned value);
static int positional_count;
static char **positional;
static int substitution(const char *source, int length, char *dest, int capacity);
static char words[LINE_BUF * 4];
static char literal[sizeof(words)];
static unsigned used;
static const char incomplete[] = "incomplete command";
static int unfinished_word, expansion_status;

static int name_start(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
}

static int name_char(char ch) {
    return name_start(ch) || (ch >= '0' && ch <= '9');
}

static const char *skip_spaces(const char *cursor) {
    while (*cursor == ' ' || *cursor == '\t') cursor++;
    if (*cursor == '#') while (*cursor && *cursor != '\n') cursor++;
    return cursor;
}

static const char *skip_lines(const char *cursor) {
    cursor = skip_spaces(cursor);
    while (*cursor == '\n') cursor = skip_spaces(cursor + 1);
    return cursor;
}

static enum operator read_operator(const char **input) {
    const char *cursor = *input;
    if (!*cursor || *cursor == ')' || (*cursor == ';' && cursor[1] == ';')) return END;
    (*input)++;
    switch (*cursor) {
    case ';': case '\n': return SEQUENCE;
    case '|':
        if (cursor[1] == '|') { (*input)++; return OR; }
        return PIPE;
    case '&':
        if (cursor[1] == '&') { (*input)++; return AND; }
        return BACKGROUND;
    case '<': return INPUT;
    case '0':
        if (cursor[1] != '<') break;
        (*input)++;
        return INPUT;
    case '2':
        if (cursor[1] != '>') break;
        (*input)++;
        if (cursor[2] == '&') { (*input)++; return DUP_ERR; }
        if (cursor[2] == '>') { (*input)++; return ERROR_APPEND; }
        return ERROR_OUT;
    case '1':
        if (cursor[1] != '>') break;
        (*input)++;
        cursor++;
        __attribute__((fallthrough));
    case '>':
        if (cursor[1] == '&') { (*input)++; return DUP_OUT; }
        if (cursor[1] == '>') { (*input)++; return APPEND; }
        return OUTPUT;
    }
    *input = cursor;
    return WORD;
}

static const char *substitution_end(const char *cursor, int depth) {
    if (depth > 8) return NULL;
    char quote = 0;
    while (*cursor) {
        char ch = *cursor++;
        if (ch == quote) quote = 0;
        else if (ch == '\\' && quote != '\'' && *cursor) cursor++;
        else if (!quote && (ch == '\'' || ch == '"')) quote = ch;
        else if ((quote != '\'' && ch == '$' && *cursor == '(') || (!quote && ch == '(')) {
            cursor = substitution_end(cursor + (ch == '$'), depth + 1);
            if (!cursor) return NULL;
            cursor++;
        } else if (!quote && ch == ')') return cursor - 1;
    }
    return NULL;
}

#include "sh_math.h"

static int expand_variable(const char **input, int expand) {
    const char *cursor = *input;
    if (*cursor == '(' && cursor[1] == '(') return arithmetic(input, expand);
    if (*cursor == '(') {
        const char *end = substitution_end(cursor + 1, 0);
        if (!end) { unfinished_word = 1; return -1; }
        *input = end + 1;
        if (!expand) return 0;
        int size = substitution(cursor + 1, end - cursor - 1, words + used, sizeof(words) - used);
        if (size < 0) return -1;
        used += size;
        return 0;
    }
    int braces = *cursor == '{';
    if (braces) cursor++;
    const char *start = cursor;
    if (*cursor && strchr("?$!#@*0123456789", *cursor)) cursor++;
    else if (name_start(*cursor)) while (name_char(*cursor)) cursor++;
    else if (!braces) { words[used++] = '$'; return 0; }
    else return -1;
    char name[64];
    unsigned length = cursor - start;
    const char *fallback = NULL;
    if (braces && *cursor == ':' && cursor[1] == '-') {
        fallback = cursor + 2;
        cursor = strchr(fallback, '}');
        if (!cursor) return -1;
    }
    if (length >= sizeof(name) || (braces && *cursor != '}')) return -1;
    *input = cursor + braces;
    if (expand) {
        memcpy(name, start, length);
        name[length] = '\0';
        if (*name == '@' || *name == '*') {
            for (int index = 0; index < positional_count; index++) {
                unsigned size = strlen(positional[index]);
                if (size + 1 >= sizeof(words) - used) return -1;
                if (index) words[used++] = ' ';
                memcpy(words + used, positional[index], size);
                used += size;
            }
            return 0;
        }
        const char *value = variable(name);
        unsigned size = strlen(value);
        if (!size && fallback) { value = fallback; size = cursor - fallback; }
        if (size >= sizeof(words) - used) return -1;
        memcpy(words + used, value, size);
        used += size;
    }
    return 0;
}

static char *read_word(const char **input, int expand, int *quoted) {
    const char *cursor = *input;
    unfinished_word = 0;
    char *result = words + used;
    char quote = 0;
    *quoted = 0;
    if (*cursor == '~' && (!cursor[1] || strchr("/ \t\n|&;<>()", cursor[1]))) {
        const char *home = variable("HOME");
        unsigned size = strlen(home);
        if (size >= sizeof(words) - used) return NULL;
        memcpy(words + used, home, size);
        memset(literal + used, 1, size);
        used += size;
        cursor++;
        if (size && home[size - 1] == '/' && *cursor == '/') cursor++;
    }
    while (*cursor) {
        char ch = *cursor;
        if (!quote && strchr(" \t\n|&;<>()", ch)) break;
        cursor++;
        unsigned start = used;
        if (used >= sizeof(words) - 1) return NULL;
        if (ch == quote) quote = 0;
        else if (!quote && (ch == '\'' || ch == '"')) { quote = ch; *quoted = 1; }
        else if (ch == '\\' && quote != '\'') {
            if (!*cursor) { unfinished_word = 1; return NULL; }
            if (*cursor == '\n') { cursor++; continue; }
            if (quote && !strchr("\\\"$", *cursor)) words[used++] = ch;
            else words[used++] = *cursor++;
        } else if (ch == '$' && quote != '\'') {
            if (expand_variable(&cursor, expand) < 0) return NULL;
        } else words[used++] = ch;
        memset(literal + start, quote || ch == '\\' ? 1 : ch == '$' ? 2 : 0, used - start);
    }
    if (quote) { unfinished_word = 1; return NULL; }
    if (cursor == *input || used >= sizeof(words)) return NULL;
    words[used++] = '\0';
    *input = cursor;
    return result;
}

#include "sh_glob.h"

static int assignment_word(const char *word) {
    if (!name_start(*word)) return 0;
    while (name_char(*word)) word++;
    return *word == '=';
}

static int add_arguments(struct command *cmd, const char *raw, char *word, int quoted, int expand) {
    int length = strlen(word);
    if (cmd->argc == cmd->assignments && assignment_word(raw)) {
        cmd->assignments++;
        cmd->argv[cmd->argc++] = word;
        return 0;
    }
    if (expand && !strncmp(raw, "\"$@\"", 4) && (!raw[4] || strchr(" \t\n|&;<>()", raw[4]))) {
        if (cmd->argc + positional_count > MAX_ARGS) return -1;
        for (int index = 0; index < positional_count; index++) cmd->argv[cmd->argc++] = positional[index];
        return 0;
    }
    if (!expand || (!length && quoted)) { cmd->argv[cmd->argc++] = word; return 0; }
    char *end = word + length;
    while (word < end) {
        if (literal[word - words] == 2 && strchr(" \t\n", *word)) { word++; continue; }
        char *field = word;
        while (word < end && !(literal[word - words] == 2 && strchr(" \t\n", *word))) word++;
        if (word < end) *word++ = '\0';
        if (cmd->argc == MAX_ARGS || glob_field(cmd, field) < 0) return -1;
    }
    return 0;
}

static const char *parse_pipeline(const char **input, struct pipeline *pipeline, int expand) {
    used = 0;
    pipeline->count = 0;
    for (;;) {
        if (pipeline->count == MAX_CMDS) return "too many pipeline stages";
        struct command *cmd = &pipeline->commands[pipeline->count++];
        cmd->argc = cmd->redirects = cmd->assignments = expansion_status = 0;
        int quoted, saw_word = 0;
        for (;;) {
            *input = skip_spaces(*input);
            enum operator op = read_operator(input);
            if (op == WORD) {
                if (cmd->argc == MAX_ARGS) return "too many arguments";
                const char *raw = *input;
                char *word = read_word(input, expand, &quoted);
                if (!word) return unfinished_word ? incomplete : "invalid word or expansion too long";
                saw_word = 1;
                if (add_arguments(cmd, raw, word, quoted, expand)) return "too many expanded arguments";
            } else if (op >= INPUT) {
                if (cmd->redirects == MAX_REDIR) return "too many redirections";
                *input = skip_spaces(*input);
                if (read_operator(input) != WORD) return "missing redirection target";
                char *path = read_word(input, expand, &quoted);
                if (!path) return unfinished_word ? incomplete : "invalid redirection target";
                if (expand && (op == DUP_OUT || op == DUP_ERR) &&
                    (!*path || path[1] || !strchr("012", *path))) return "invalid file descriptor";
                cmd->redirect[cmd->redirects++] = (struct redirection){op, path};
            } else {
                if (!saw_word && !cmd->redirects) return "missing command";
                cmd->argv[cmd->argc] = NULL;
                cmd->expansion_status = expansion_status;
                *input = skip_lines(*input);
                if (op == PIPE) {
                    if (!**input) return "unfinished pipeline";
                    break;
                }
                if ((op == AND || op == OR) && !**input) return "unfinished pipeline";
                pipeline->next = op;
                return NULL;
            }
        }
    }
}

#endif

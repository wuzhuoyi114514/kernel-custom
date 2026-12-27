#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/wait.h>
#include "sh_parse.h"

#define MAX_ENV 32
#define ENV_SIZE 256
#define IS_DIR(s) (((s).st_mode & 0170000) == 0040000)

static int last_status, exiting, last_background, interactive;
static int interrupted, foreground;
static const char *script_name = "sh";
static int run_line(const char *line);
static char environment[MAX_ENV][ENV_SIZE];
static unsigned char exported[MAX_ENV];
static const char *const builtins[] = {
    "exit", "help", "cd", "pwd", "ls", "cat", "echo", "clear", "mkdir", "sync",
    "shutdown", "poweroff", "reboot",
    "history", "export", "unset", "env", "jobs", "wait", "true", "false", ":",
    "test", "[", "printf", "read", "set", "shift", "type", "which", "break", "continue", "return", NULL
};

static int put_text(int fd, const char *data, int size) {
    while (size > 0) {
        int count = write(fd, data, size);
        if (count <= 0) return 1;
        data += count;
        size -= count;
    }
    return 0;
}

static int error(const char *name, const char *message) {
    put_text(2, name, strlen(name));
    put_text(2, ": ", 2);
    put_text(2, message, strlen(message));
    put_text(2, "\n", 1);
    return 1;
}

static char *env_entry(const char *name, int length) {
    char *empty = NULL;
    for (int index = 0; index < MAX_ENV; index++) {
        char *entry = environment[index];
        if (!*entry && !empty) empty = entry;
        if (!strncmp(entry, name, length) && entry[length] == '=') return entry;
    }
    return empty;
}

enum assignment_mode { LOCAL, EXPORT, UNSET };

static int set_variable(const char *assignment, enum assignment_mode mode) {
    const char *end = assignment;
    while (name_char(*end)) end++;
    int length = end - assignment;
    if (!name_start(*assignment) || length >= 64 || strlen(assignment) >= ENV_SIZE ||
        (*end && (*end != '=' || mode == UNSET)) || (!*end && mode == LOCAL))
        return error(assignment, "invalid variable");
    char *entry = env_entry(assignment, length);
    if (!entry) return mode == UNSET ? 0 : error("sh", "environment full");
    int index = (entry - (char *)environment) / ENV_SIZE;
    if (mode == UNSET) {
        *entry = '\0';
        exported[index] = 0;
    } else {
        if (*end) strcpy(entry, assignment);
        else if (!*entry) { strcpy(entry, assignment); strcpy(entry + length, "="); }
        if (mode == EXPORT) exported[index] = 1;
    }
    return 0;
}

static int assign_value(const char *name, const char *value, enum assignment_mode mode) {
    char assignment[ENV_SIZE];
    int length = strlen(name);
    if (length + 1 + strlen(value) >= ENV_SIZE) return error(name, "value too long");
    strcpy(assignment, name);
    assignment[length] = '=';
    strcpy(assignment + length + 1, value);
    return set_variable(assignment, mode);
}

static const char *decimal(unsigned value) {
    static char number[12];
    char *digit = number + sizeof(number) - 1;
    do { *--digit = '0' + value % 10; value /= 10; } while (value);
    return digit;
}

static const char *variable(const char *name) {
    if (!strcmp(name, "?")) return decimal(last_status);
    if (!strcmp(name, "$")) return decimal(getpid());
    if (!strcmp(name, "!")) return last_background ? decimal(last_background) : "";
    if (!strcmp(name, "#")) return decimal(positional_count);
    if (*name >= '0' && *name <= '9') {
        if (!name[1] && *name == '0') return script_name;
        int index = *name - '0';
        return index && index <= positional_count ? positional[index - 1] : "";
    }
    int length = strlen(name);
    char *entry = env_entry(name, length);
    return entry && *entry ? entry + length + 1 : "";
}

static void update_pwd(void) {
    char assignment[ENV_SIZE] = "PWD=";
    if (getcwd(assignment + 4, sizeof(assignment) - 4)) set_variable(assignment, EXPORT);
}

#include "sh_path.h"
#include <initctl.h>
#include "sh_edit.h"

struct job {
    int count, status, last_pid, number, pid[MAX_CMDS];
    char name[32];
};
static struct job jobs[MAX_CMDS];
static int job_count;

static int collect(struct job *job, int options) {
    int running = 0;
    for (int index = 0; index < job->count; index++) {
        if (!job->pid[index]) continue;
        int status = 0;
        int result = waitpid(job->pid[index], &status, options);
        if (!result) { running = 1; continue; }
        if (index == job->count - 1) job->status = result < 0 ? 1 : status;
        job->pid[index] = 0;
    }
    return running;
}

static int check_jobs(int wait, int list) {
    int status = 0, kept = 0;
    for (int index = 0; index < job_count; index++) {
        struct job *job = &jobs[index];
        int running = collect(job, wait ? 0 : WNOHANG);
        if (list) printf("[%d] %s %s\n", job->number, running ? "Running" : "Done", job->name);
        if (running || (!wait && !list)) {
            if (kept != index) jobs[kept] = *job;
            kept++;
        }
        status = job->status;
    }
    job_count = kept;
    return status;
}

static int wait_jobs(char **args) {
    if (!*args) { check_jobs(1, 0); return 0; }
    int status = 0;
    while (*args) {
        const char *arg = *args++;
        int by_number = *arg == '%', id;
        if (integer(arg + by_number, &id) || id < 1) return error(arg, "invalid job");
        status = 127;
        int index = 0;
        while (index < job_count && (by_number ? jobs[index].number : jobs[index].last_pid) != id) index++;
        if (index == job_count) { error(arg, "unknown job"); continue; }
        collect(&jobs[index], 0);
        status = jobs[index].status;
        job_count--;
        memmove(jobs + index, jobs + index + 1, (job_count - index) * sizeof(*jobs));
    }
    return status;
}

static int copy_file(const char *path) {
    int from_stdin = !path || !strcmp(path, "-");
    int fd = from_stdin ? 0 : open(path, O_RDONLY);
    if (fd < 0) return error(path, "cannot open");
    char buffer[512];
    int count, failed = 0;
    while ((count = read(fd, buffer, sizeof(buffer))) > 0) {
        if (put_text(1, buffer, count)) { failed = error("cat", "write failed"); break; }
    }
    if (count == -2) { interrupted = 1; failed = 130; }
    else if (count < 0) failed = error(path ? path : "stdin", "read failed");
    if (!from_stdin) close(fd);
    return failed;
}

#define LS_LONG 1
#define LS_ALL  2
#define LS_DIR  4
static unsigned ls_options;
static int mode_line(const char *name, const struct stat *info) {
    char mode[11];
    mode[0] = IS_DIR(*info) ? 'd' : '-';
    for (int i = 0; i < 9; i++)
        mode[i + 1] = info->st_mode & (0400u >> i) ? "rwxrwxrwx"[i] : '-';
    mode[10] = 0;
    return printf("%s %d %s\n", mode, (int)info->st_size, name) < 0;
}
static int list_directory(const char *path) {
    struct stat info;
    if (sys_stat(path, &info)) return error(path, "cannot access");
    if (!(ls_options & LS_DIR) && IS_DIR(info)) {
        int fd = open(path, O_RDONLY);
        if (fd < 0) return error(path, "cannot open");
        struct dirent entry;
        int count, first = 1, failed = 0;
        while ((count = getdents(fd, &entry, sizeof(entry))) > 0) {
            if (!*entry.d_name || (!(ls_options & LS_ALL) && entry.d_name[0] == '.')) continue;
            if (!(ls_options & LS_LONG)) {
                if (printf("%s%s", first ? "" : "  ", entry.d_name) < 0) failed = 1;
                first = 0;
                continue;
            }
            char child[256];
            int len = strlen(path), slash = len && path[len - 1] != '/';
            if (len + slash + strlen(entry.d_name) >= (int)sizeof child) {
                failed = error(entry.d_name, "path too long");
                continue;
            }
            memcpy(child, path, len);
            if (slash) child[len++] = '/';
            strcpy(child + len, entry.d_name);
            struct stat child_info;
            if (sys_stat(child, &child_info)) failed = error(child, "cannot access");
            else failed |= mode_line(entry.d_name, &child_info);
        }
        close(fd);
        if (count < 0) return error(path, "cannot list directory");
        if (!(ls_options & LS_LONG) && putchar('\n') == EOF) failed = 1;
        return failed;
    }
    return (ls_options & LS_LONG ? mode_line(path, &info) : puts(path) == EOF) ? 1 : 0;
}

static int make_paths(const char *path) {
    char buffer[256];
    int len = strlen(path);
    if (!len || len >= (int)sizeof buffer) return error(path, "path too long");
    memcpy(buffer, path, len + 1);
    for (int i = 1; i <= len; i++) {
        if (buffer[i] && buffer[i] != '/') continue;
        char saved = buffer[i];
        buffer[i] = 0;
        struct stat info;
        if (sys_mkdir(buffer) < 0 && (sys_stat(buffer, &info) || !IS_DIR(info))) {
            buffer[i] = saved;
            return error(path, "cannot create directory");
        }
        buffer[i] = saved;
    }
    return 0;
}
static int is_builtin(const char *name) {
    for (int index = 0; builtins[index]; index++)
        if (!strcmp(name, builtins[index])) return 1;
    return 0;
}

static int prepare_command(struct command *cmd) {
    int count = cmd->assignments;
    for (int index = 0; index < count; index++)
        if (set_variable(cmd->argv[index], count == cmd->argc ? LOCAL : EXPORT)) return 1;
    cmd->argc -= count;
    memmove(cmd->argv, cmd->argv + count, (cmd->argc + 1) * sizeof(char *));
    return 0;
}

#include "sh_builtins.h"

static int builtin(struct command *cmd) {
    if (!cmd->argc) return cmd->expansion_status;
    char **args = cmd->argv;
    const char *name = args[0];
    struct shell_function *function = find_function(name);
    if (function) return call_function(function, cmd);
    if (!strcmp(name, "return")) {
        if (!call_depth) return error(name, "outside function");
        int status = last_status;
        if (cmd->argc > 2 || (args[1] && integer(args[1], &status))) return error(name, "expected a number");
        returning = 1;
        return status & 255;
    }
    if (!strcmp(name, "test") || !strcmp(name, "[")) {
        int count = cmd->argc - 1;
        if (*name == '[' && (!count || strcmp(args[count--], "]"))) { error(name, "missing ]"); return 2; }
        int status = test_args(count, args + 1);
        if (status == 2) error(name, "invalid expression");
        return status;
    }
    if (!strcmp(name, "printf")) return format_output(cmd->argc, args);
    if (!strcmp(name, "read")) return read_values(cmd->argc, args);
    if (!strcmp(name, "set") && args[1]) {
        if (strcmp(args[1], "--")) return error(name, "expected --");
        return set_arguments(cmd->argc - 2, args + 2);
    }
    if (!strcmp(name, "shift")) {
        int amount = 1;
        if (cmd->argc > 2 || (args[1] && integer(args[1], &amount)) || amount < 0 || amount > positional_count)
            return error(name, "invalid count");
        if (amount) positional += amount;
        positional_count -= amount;
        return 0;
    }
    if (!strcmp(name, "break") || !strcmp(name, "continue")) {
        if (!loop_depth) return error(name, "outside loop");
        loop_action = *name == 'b' ? 1 : 2;
        return 0;
    }
    if (!strcmp(name, "type") || !strcmp(name, "which")) {
        int status = 0;
        for (int index = 1; index < cmd->argc; index++) {
            const char *arg = args[index];
            if (find_function(arg)) printf("%s is a shell function\n", arg);
            else if (is_builtin(arg)) printf("%s is a shell builtin\n", arg);
            else {
                const char *path = search_path(arg, variable("PATH"));
                if (!path) status = error(arg, "not found");
                else puts(path);
            }
        }
        return status;
    }
    if (!strcmp(name, "help")) {
        puts("Built-ins: cd pwd ls cat echo printf read mkdir sync clear history help exit");
        puts("Files: cp [-r] SRC DEST, mv SRC DEST, rm [-rdf] FILE, touch [-c] FILE");
        puts("Search: grep [-Finvcq] STRING [FILE], find [PATH] [-name GLOB] [-type f|d]");
        puts("Editor: edit FILE    Ctrl+O save, Ctrl+X exit");
        puts("Power: shutdown (poweroff), reboot through init");
        puts("Variables: NAME=value export env unset set -- shift $NAME $? $$ $! $# $@ $1");
        puts("Expansion: $(command) $((expression)) ~ * ? [abc]   Lookup: type which");
        puts("Commands: | ; && || ! & jobs wait [PID|%job]     Files: < > >> 2> 2>> 2>&1 1>&2");
        puts("Functions: name() { commands; return 0; }    Groups: { commands; } >file");
        puts("Scripts: if then elif else fi; for in while until do done; break continue test [ ]");
        puts("Patterns: case word in pattern) commands ;; esac    Subshell: (commands)");
        puts("Editing: arrows, Tab, Ctrl+A/E/U/C/D     Scripts: sh -c 'command', sh file");
        puts("System tools: ps, uname [-a|-s|-r|-m], free, uptime, input");
        puts("Graphics: compositor (Wayland demo, Tab to focus, arrows to move, Q to quit)");
        puts("System files: /proc/version, uptime, meminfo, mounts, tasks, input, net");
        puts("Network: net, net ping ADDRESS, net dns NAME, net http HOST [PORT]");
        return 0;
    }
    if (!strcmp(name, "exit")) {
        if (cmd->argc > 2) return error(name, "too many arguments");
        int status = last_status;
        if (args[1]) {
            status = 0;
            if (!*args[1]) return error(name, "expected a number");
            for (const char *digit = args[1]; *digit; digit++) {
                if (*digit < '0' || *digit > '9') return error(name, "expected a number");
                status = (status * 10 + *digit - '0') & 255;
            }
        }
        exiting = 1;
        return status;
    }
    if (!strcmp(name, "cd")) {
        if (cmd->argc > 2) return error(name, "too many arguments");
        int previous = args[1] && !strcmp(args[1], "-");
        const char *dir = previous ? variable("OLDPWD") : args[1] ? args[1] : variable("HOME");
        char old[256];
        if (!getcwd(old, sizeof(old))) return error("cd", "cannot read working directory");
        if (chdir(dir) < 0) return error(dir, "no such directory");
        assign_value("OLDPWD", old, EXPORT);
        update_pwd();
        if (previous) puts(variable("PWD"));
        return 0;
    }
    if (!strcmp(name, "pwd")) {
        char cwd[256];
        return !getcwd(cwd, sizeof(cwd)) || puts(cwd) == EOF;
    }
    if (!strcmp(name, "echo")) {
        int first = args[1] && !strcmp(args[1], "-n") ? 2 : 1;
        for (int index = first; index < cmd->argc; index++) {
            if (index > first && putchar(' ') == EOF) return 1;
            if (put_text(1, args[index], strlen(args[index]))) return 1;
        }
        return first == 1 && putchar('\n') == EOF;
    }
    if (!strcmp(name, "sync")) return sys_sync() < 0 ? error(name, "disk flush failed") : 0;
    if (!strcmp(name, "clear")) return sys_clear() < 0;
    if (!strcmp(name, "shutdown") || !strcmp(name, "poweroff") || !strcmp(name, "reboot")) {
        if (cmd->argc != 1) return error(name, "takes no arguments");
        struct init_request request = {0};
        request.action = !strcmp(name, "reboot") ? INIT_REBOOT : INIT_POWEROFF;
        int result = sys_initctl(INIT_POST, &request, 0);
        if (!result) return 0;
        if (result == -EACCES) return error(name, "root privileges required");
        if (result == -ENODEV)
            result = sys_power(!strcmp(name, "reboot") ? POWER_REBOOT : POWER_OFF);
        if (result == -EACCES) return error(name, "run from the initial shell");
        if (result == -ENODEV) return error(name, "power operation unavailable");
        return error(name, "power operation failed");
    }
    if (!strcmp(name, "true") || !strcmp(name, ":")) return 0;
    if (!strcmp(name, "false")) return 1;
    if (!strcmp(name, "history")) {
        for (int index = 0; index < history_count; index++) printf("%d  %s\n", index + 1, history[index]);
        return 0;
    }
    if (!strcmp(name, "jobs")) { check_jobs(0, 1); return 0; }
    if (!strcmp(name, "wait")) return wait_jobs(args + 1);
    if (!strcmp(name, "env") || !strcmp(name, "set") || (!strcmp(name, "export") && !args[1])) {
        for (int index = 0; index < MAX_ENV; index++)
            if (*environment[index] && (exported[index] || !strcmp(name, "set"))) puts(environment[index]);
        return 0;
    }
    if (!strcmp(name, "ls")) {
        int index = 1;
        ls_options = 0;
        for (; index < cmd->argc && args[index][0] == '-' && args[index][1]; index++)
            for (const char *p = args[index] + 1; *p; p++) {
                if (*p == 'a') ls_options |= LS_ALL;
                else if (*p == 'l') ls_options |= LS_LONG;
                else if (*p == 'd') ls_options |= LS_DIR;
                else if (*p != '1' && *p != 'F') return error(name, "invalid option");
            }
        if (index == cmd->argc) return list_directory(".");
        int failed = 0;
        for (; index < cmd->argc; index++) failed |= list_directory(args[index]);
        return failed;
    }
    if (!strcmp(name, "mkdir")) {
        int index = 1, parents = 0;
        for (; index < cmd->argc && args[index][0] == '-' && args[index][1]; index++)
            for (const char *p = args[index] + 1; *p; p++)
                if (*p == 'p') parents = 1;
                else return error(name, "invalid option");
        if (index == cmd->argc) return error(name, "missing argument");
        int failed = 0;
        for (; index < cmd->argc; index++) {
            if (parents) failed |= make_paths(args[index]);
            else if (sys_mkdir(args[index]) < 0) failed = error(args[index], "cannot create directory");
        }
        return failed;
    }
    if (!strcmp(name, "cat") && !args[1]) return copy_file(NULL);
    if (!args[1]) return error(name, "missing argument");
    int failed = 0;
    for (int index = 1; index < cmd->argc; index++) {
        const char *arg = args[index];
        if (!strcmp(name, "cat")) {
            failed |= copy_file(arg);
            if (interrupted) return 130;
        } else failed |= set_variable(arg, !strcmp(name, "unset") ? UNSET : EXPORT);
    }
    return failed;
}

static int redirect(const char *path, int flags, int target) {
    int fd = open(path, flags);
    if (fd < 0) return error(path, "cannot open");
    if (fd == target) return 0;
    int failed = dup2(fd, target) < 0;
    close(fd);
    return failed;
}

static int apply_redirects(const struct command *cmd) {
    for (int index = 0; index < cmd->redirects; index++) {
        const struct redirection *redir = &cmd->redirect[index];
        enum operator op = redir->op;
        if (op == DUP_ERR || op == DUP_OUT) {
            if (dup2(redir->path[0] - '0', op == DUP_ERR ? 2 : 1) < 0) return error("sh", "dup2 failed");
            continue;
        }
        int target = op == INPUT ? 0 : (op == ERROR_OUT || op == ERROR_APPEND ? 2 : 1);
        int flags = op == INPUT ? O_RDONLY : O_WRONLY | O_CREAT |
                    (op == APPEND || op == ERROR_APPEND ? O_APPEND : O_TRUNC);
        if (redirect(redir->path, flags, target)) return 1;
    }
    return 0;
}

static int saved_base = 256;

static void restore_fds(int saved) {
    while (saved) {
        saved--;
        dup2(saved_base + saved, saved);
        close(saved_base + saved);
    }
    saved_base += 3;
}

static int push_redirects(struct command *cmd) {
    saved_base -= 3;
    int saved = 0;
    while (saved < 3 && dup2(saved, saved_base + saved) >= 0) saved++;
    if (saved == 3 && !apply_redirects(cmd)) return 0;
    restore_fds(saved);
    return 1;
}

static int parent_builtin(struct command *cmd) {
    int redirecting = cmd->redirects != 0;
    if (redirecting && push_redirects(cmd)) return 1;
    int status = prepare_command(cmd) ? 1 : builtin(cmd);
    if (redirecting) restore_fds(3);
    return status;
}

static int child_command(struct command *cmd, int input, int output[2], int background) {
    interactive = job_count = 0;
    if (background) foreground = 0;
    if (input >= 0) {
        if (dup2(input, 0) < 0) return 1;
        close(input);
    } else if (background && redirect("/dev/null", O_RDONLY, 0)) return 1;
    if (output[1] >= 0) {
        close(output[0]);
        if (dup2(output[1], 1) < 0) return 1;
        close(output[1]);
    }
    if (apply_redirects(cmd) || prepare_command(cmd)) return 1;
    if (!cmd->argc || is_builtin(cmd->argv[0]) || find_function(cmd->argv[0])) return builtin(cmd);
    const char *path = search_path(cmd->argv[0], variable("PATH"));
    if (!path) { error(cmd->argv[0], "not found"); return 127; }
    char *envp[MAX_ENV + 1];
    int count = 0;
    for (int index = 0; index < MAX_ENV; index++)
        if (exported[index]) envp[count++] = environment[index];
    envp[count] = NULL;
    execve(path, cmd->argv, envp);
    error(cmd->argv[0], "cannot execute");
    return 126;
}

static int run_pipeline(struct pipeline *pipeline) {
    int background = pipeline->next == BACKGROUND;
    struct command *first = pipeline->commands;
    if (!background && pipeline->count == 1 && (first->argc == first->assignments ||
        (!first->assignments && (is_builtin(first->argv[0]) || find_function(first->argv[0])))))
        return parent_builtin(first);
    if (background && job_count == MAX_CMDS) {
        check_jobs(0, 1);
        if (job_count == MAX_CMDS) return error("sh", "too many jobs");
    }
    struct job job = {0};
    int input = -1;
    for (int index = 0; index < pipeline->count; index++) {
        int output[2] = {-1, -1};
        if (index + 1 < pipeline->count && pipe(output) < 0) break;
        int pid = fork();
        if (!pid) exit(child_command(&pipeline->commands[index], input, output, background));
        if (input >= 0) close(input);
        if (output[1] >= 0) close(output[1]);
        input = output[0];
        if (pid < 0) break;
        job.pid[job.count++] = pid;
    }
    if (input >= 0) close(input);
    if (job.count != pipeline->count) {
        collect(&job, 0);
        return error("sh", "cannot start pipeline");
    }
    if (background) {
        strncpy(job.name, first->argc ? first->argv[0] : ":", sizeof(job.name) - 1);
        job.number = job_count ? jobs[job_count - 1].number + 1 : 1;
        last_background = job.last_pid = job.pid[job.count - 1];
        jobs[job_count++] = job;
        if (interactive) printf("[%d] %d\n", job.number, last_background);
        return 0;
    }
    collect(&job, 0);
    return job.status;
}

static int substitution(const char *source, int length, char *dest, int capacity) {
    int ends[2];
    if (length >= LINE_BUF || pipe(ends) < 0) return -1;
    int pid = fork();
    if (!pid) {
        char script[LINE_BUF];
        memcpy(script, source, length);
        script[length] = '\0';
        close(ends[0]);
        if (dup2(ends[1], 1) < 0) exit(1);
        close(ends[1]);
        interactive = job_count = loop_depth = loop_action = 0;
        exit(run_line(script));
    }
    close(ends[1]);
    if (pid < 0) { close(ends[0]); return -1; }
    char block[256];
    int size = 0, count, newlines = 0;
    while ((count = read(ends[0], block, sizeof(block))) > 0) {
        for (int index = 0; index < count; index++) {
            if (block[index] == '\n') { if (newlines < capacity) newlines++; continue; }
            if (!block[index] || size + newlines + 1 >= capacity) { size = -1; break; }
            memset(dest + size, '\n', newlines);
            size += newlines;
            newlines = 0;
            dest[size++] = block[index];
        }
        if (size < 0) break;
    }
    close(ends[0]);
    int status;
    if (waitpid(pid, &status, 0) != pid || count < 0) return -1;
    expansion_status = status;
    return size;
}

#include "sh_flow.h"

int main(int argc, char **argv, char **envp) {
    static char line[LINE_BUF];
    set_variable("PATH=" DEFAULT_PATH, EXPORT);
    set_variable("HOME=/root", EXPORT);
    set_variable("USER=root", EXPORT);
    set_variable("SHELL=/bin/sh", EXPORT);
    for (int index = 0; envp[index]; index++) set_variable(envp[index], EXPORT);
    update_pwd();
    foreground = sys_isatty(0);
    interactive = argc <= 1 && foreground;
    if (!interactive) {
        if (argc > 1 && !strcmp(argv[1], "-c")) {
            if (argc < 3) return error("sh", "missing command");
            if (argc > 3) { script_name = argv[3]; positional = argv + 4; positional_count = argc - 4; }
            return run_line(argv[2]);
        }
        int fd = 0;
        if (argc > 1) {
            script_name = argv[1]; positional = argv + 2; positional_count = argc - 2;
            if (strcmp(script_name, "-s") && strcmp(script_name, "-")) fd = open(script_name, O_RDONLY);
        }
        if (fd < 0) return error(script_name, "cannot open script");
        run_stream(fd, line);
        close(fd);
        return last_status;
    }
    int profile = open("/etc/profile", O_RDONLY);
    if (profile >= 0) {
        interactive = 0;
        script_name = "/etc/profile";
        run_stream(profile, line);
        close(profile);
        script_name = "sh";
        interactive = 1;
    }
    if (!exiting && !access("/etc/motd", 0)) copy_file("/etc/motd");
    run_stream(0, line);
    puts("Goodbye!");
    return last_status;
}

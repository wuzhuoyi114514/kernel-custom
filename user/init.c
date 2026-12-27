/* AkaOS PID 1 uses fixed storage for long-running supervision. */
#include <initctl.h>
#include <syscall.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <time.h>
#include <sys/wait.h>
#define SERVICES 32
#define CONFIG_MAX 16
struct service {
    char id[32], command[256];
    int action, pid, status;
    unsigned started, launched, due, failures, stopping, launches;
    int present, enabled, done;
};
static struct service services[SERVICES], config[CONFIG_MAX];
static char buffer[8192];
static unsigned now, boot_started;
static int dirty = 1, quiet = 0, powering = 0;
static char version_text[96] = "AkaOS 0.1 x86_64";
static char *environment[] = {"PATH=/bin:/sbin:/usr/bin:/usr/sbin:/usr/local/bin",
    "HOME=/root", "USER=root", "LOGNAME=root", "SHELL=/bin/sh", "TERM=linux", NULL};
static unsigned seconds(void) {
    struct timespec ts = {0};
    sys_clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec;
}
static unsigned milliseconds(void) {
    struct timespec ts = {0};
    sys_clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000u + ts.tv_nsec / 1000000u;
}
static unsigned append(char *out, unsigned used, unsigned capacity, const char *text) {
    while (*text && used + 1 < capacity) out[used++] = *text++;
    if (used < capacity) out[used] = 0;
    return used;
}
static unsigned append_number(char *out, unsigned used, unsigned capacity, unsigned value) {
    char digits[12];
    unsigned count = 0;
    do { digits[count++] = '0' + value % 10; value /= 10; } while (value);
    while (count && used + 1 < capacity) out[used++] = digits[--count];
    if (used < capacity) out[used] = 0;
    return used;
}
/* One write per line keeps PID 1 messages from interleaving with services. */
static void log_message(const char *tag, const char *text, int visible) {
    char line[640];
    unsigned used = 0;
    if (!visible) return;
    while (*tag && used < sizeof line - 2) line[used++] = *tag++;
    if (used) line[used++] = ' ';
    while (*text && used < sizeof line - 2) line[used++] = *text++;
    line[used++] = '\n';
    sys_write(1, line, used);
}
static void log_service(const char *tag, const char *verb, const struct service *service,
                        const char *tail, int visible) {
    char text[512];
    unsigned used = append(text, 0, sizeof text, verb);
    if (used + 1 < sizeof text) text[used++] = ' ';
    for (const char *p = service->id; *p && used + 1 < sizeof text; p++) text[used++] = *p;
    if (service->command[0] && used + 20 < sizeof text) {
        text[used++] = ' ';
        text[used++] = '(';
        for (const char *p = service->command; *p && used + 2 < sizeof text; p++)
            text[used++] = *p;
        text[used++] = ')';
    }
    if (tail)
        while (*tail && used + 1 < sizeof text) text[used++] = *tail++;
    text[used] = 0;
    log_message(tag, text, visible);
}
static const char *duration_text(unsigned elapsed) {
    static char text[40];
    unsigned used = append(text, 0, sizeof text, " in ");
    used = append_number(text, used, sizeof text, elapsed / 1000);
    unsigned fraction = elapsed % 1000;
    if (used + 6 < sizeof text) {
        text[used++] = '.';
        text[used++] = '0' + fraction / 100;
        text[used++] = '0' + fraction / 10 % 10;
        text[used++] = '0' + fraction % 10;
        text[used++] = 's';
        text[used++] = '.';
    }
    text[used] = 0;
    return text;
}
static const char *status_text(int status) {
    static char text[32];
    unsigned used = append(text, 0, sizeof text, " (status ");
    used = append_number(text, used, sizeof text, (unsigned)status);
    if (used + 2 < sizeof text) {
        text[used++] = ')';
        text[used++] = '.';
    }
    text[used] = 0;
    return text;
}
static const char *restart_text(unsigned delay) {
    static char text[32];
    unsigned used = append(text, 0, sizeof text, " in ");
    used = append_number(text, used, sizeof text, delay);
    if (used + 2 < sizeof text) {
        text[used++] = 's';
        text[used++] = '.';
    }
    text[used] = 0;
    return text;
}
static int cmdline_quiet(void) {
    int fd = sys_open("/proc/cmdline", O_RDONLY);
    if (fd < 0) return 0;
    char line[512];
    int used = 0, count;
    while (used < (int)sizeof line - 1 &&
           (count = sys_read(fd, line + used, sizeof line - 1 - used)) > 0) used += count;
    sys_close(fd);
    line[used] = 0;
    int found = 0;
    for (char *word = line; *word;) {
        while (*word == ' ' || *word == '\t' || *word == '\n') word++;
        char *start = word;
        while (*word && *word != ' ' && *word != '\t' && *word != '\n') word++;
        char saved = *word;
        if (saved) *word = 0;
        if (!strcmp(start, "quiet") || !strcmp(start, "boot_silent")) found = 1;
        if (!saved) break;
        *word++ = saved;
    }
    return found;
}
static void welcome(void) {
    int fd = sys_open("/proc/version", O_RDONLY);
    if (fd >= 0) {
        int used = sys_read(fd, version_text, sizeof version_text - 1);
        sys_close(fd);
        if (used > 0) {
            while (used && (version_text[used-1] == '\n' || version_text[used-1] == '\r' ||
                            version_text[used-1] == ' ')) used--;
            version_text[used] = 0;
        }
    }
    if (quiet) return;
    char text[160];
    unsigned used = append(text, 0, sizeof text, "Welcome to ");
    used = append(text, used, sizeof text, version_text);
    used = append(text, used, sizeof text, "!");
    log_message("", text, 1);
}
static int launch(const char *command) {
    int pid = sys_fork();
    if (pid) return pid;
    char text[256], *args[24];
    strcpy(text, command);
    char *p = text; int count = 0;
    while (*p && count < 23) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        args[count++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = 0;
    }
    args[count] = NULL;
    if (count && args[0][0] == '/') sys_execve(args[0], args, environment);
    printf("init: cannot execute %s\n", command);
    sys_exit(127);
    return 0;
}
static void stop(struct service *s) {
    if (s->pid && !s->stopping) {
        sys_initctl(INIT_TREE, (void *)(uintptr_t)s->pid, 15);
        s->stopping = now + 3;
        dirty = 1;
    }
}
static int read_config(void) {
    int fd = sys_open("/etc/inittab", O_RDONLY);
    if (fd < 0) return -1;
    int used = 0, n = 0;
    while (used < (int)sizeof buffer - 1 &&
           (n = sys_read(fd, buffer + used, sizeof buffer - 1 - used)) > 0) used += n;
    char extra;
    int overflow = sys_read(fd, &extra, 1);
    sys_close(fd);
    if (n < 0 || overflow != 0 || used == sizeof buffer - 1) return -1;
    buffer[used] = 0;
    memset(config, 0, sizeof config);
    int count = 0;
    for (char *line = buffer; *line;) {
        char *end = strchr(line, '\n');
        if (end) *end++ = 0;
        else end = line + strlen(line);
        while (*line == ' ' || *line == '\t') line++;
        unsigned len = strlen(line);
        if (len && line[len-1] == '\r') line[--len] = 0;
        if (*line && *line != '#') {
            char *fields[4]; fields[0] = line;
            for (int k = 1; k < 4; k++) {
                char *sep = strchr(fields[k-1], ':');
                if (!sep) return -1;
                *sep = 0; fields[k] = sep+1;
            }
            int action = !strcmp(fields[2], "respawn") ? 1 :
                         !strcmp(fields[2], "once") ? 2 :
                         !strcmp(fields[2], "sysinit") ? 3 :
                         !strcmp(fields[2], "shutdown") ? 4 : 0;
            if (count == CONFIG_MAX || !*fields[0] || strlen(fields[0]) >= 32 ||
                fields[1][0] || !action || fields[3][0] != '/' || strlen(fields[3]) >= 256)
                return -1;
            for (int k = 0; k < count; k++)
                if (!strcmp(config[k].id, fields[0])) return -1;
            config[count].action = action;
            strcpy(config[count].id, fields[0]);
            strcpy(config[count++].command, fields[3]);
        }
        line = end;
    }
    return count;
}
static int reload(void) {
    int count = read_config();
    if (count < 0) { puts("init: invalid /etc/inittab, configuration retained"); return -1; }
    for (int i = 0; i < SERVICES; i++) services[i].present = 0;
    for (int k = 0; k < count; k++) {
        struct service *s = NULL;
        for (int i = 0; i < SERVICES; i++)
            if (!strcmp(services[i].id, config[k].id)) { s = &services[i]; break; }
        if (!s) for (int i = 0; i < SERVICES; i++)
            if (!services[i].id[0] || (!services[i].present && !services[i].pid)) {
                int reserved = 0;
                for (int j = k+1; j < count; j++)
                    if (!strcmp(services[i].id, config[j].id)) reserved = 1;
                if (reserved) continue;
                s = &services[i]; memset(s, 0, sizeof *s); break;
            }
        if (!s) { puts("init: service table full"); return -1; }
        if (strcmp(s->command, config[k].command) || s->action != config[k].action) {
            stop(s); s->done = 0; s->failures = 0; s->due = now;
        }
        strcpy(s->id, config[k].id); strcpy(s->command, config[k].command);
        s->action = config[k].action; s->present = s->enabled = 1;
    }
    for (int i = 0; i < SERVICES; i++)
        if (!services[i].present) { services[i].enabled = 0; stop(&services[i]); }
    dirty = 1;
    return 0;
}
static void reap(void) {
    int status, pid;
    while ((pid = sys_waitpid(-1, &status, WNOHANG)) > 0) {
        for (int i = 0; i < SERVICES; i++) {
            struct service *s = &services[i];
            if (s->pid != pid) continue;
            int stopping = s->stopping || powering;
            unsigned runtime = now - s->started;
            sys_initctl(INIT_TREE, (void *)(uintptr_t)pid, 9);
            s->pid = 0; s->status = status; s->done = 1;
            if (stopping || status == 0) {
                log_service("[  OK  ]", stopping ? "Stopped" : "Finished", s, ".", !quiet);
                s->failures = 0;
            } else {
                log_service("[FAILED]", "Failed", s, status_text(status), !quiet);
                if (runtime >= 5) s->failures = 0;
                else if (s->failures < 5) s->failures++;
            }
            s->due = now + (stopping ? 0 : (1u << s->failures));
            if (!stopping && s->enabled && s->action == 1 && s->failures)
                log_service("[  OK  ]", "Scheduled restart of", s,
                            restart_text(1u << s->failures), !quiet);
            s->stopping = 0; dirty = 1;
        }
    }
}
static char status_buffer[12288];
static unsigned status_size;
static void put(const char *text) {
    while (*text && status_size < sizeof status_buffer) status_buffer[status_size++] = *text++;
}
static void number(unsigned n) {
    char text[12]; unsigned len = 0;
    do { text[len++] = '0' + n%10; n /= 10; } while (n);
    while (len && status_size < sizeof status_buffer) status_buffer[status_size++] = text[--len];
}
static void report(void) {
    if (!dirty) return;
    status_size = 0;
    put("AkaOS init PID 1\nID PID STATE RESTARTS EXIT COMMAND\n");
    for (int i = 0; i < SERVICES; i++) {
        struct service *s = &services[i];
        if (!s->id[0] || (!s->present && !s->pid)) continue;
        put(s->id); put(" "); number(s->pid); put(" ");
        put(s->stopping ? "stopping" : s->pid ? "running" : !s->enabled ? "stopped" :
            s->action == 4 ? "shutdown" : s->done && s->action != 1 ? "done" : "backoff");
        put(" "); number(s->launches ? s->launches - 1 : 0); put(" "); number(s->status);
        put(" "); put(s->command); put("\n");
    }
    int fd = sys_open("/run/init.status", O_WRONLY|O_CREAT|O_TRUNC);
    if (fd < 0) return;
    if (sys_write(fd, status_buffer, status_size) == (int)status_size) dirty = 0;
    sys_close(fd);
}
static void wait_tick(void) {
    sys_initctl(INIT_WAIT, NULL, 0);
    now = seconds(); reap();
}
static void run_hook(struct service *s) {
    s->pid = launch(s->command); s->started = now;
    if (s->pid <= 0) {
        s->pid = 0; s->status = 127; s->done = 1;
        log_service("[FAILED]", "Failed", s, status_text(127), !quiet);
        return;
    }
    s->launches++;
    unsigned limit = now + 10;
    while (s->pid > 0 && now < limit) wait_tick();
    if (s->pid > 0) sys_initctl(INIT_TREE, (void *)(uintptr_t)s->pid, 9);
    s->done = 1;
}
static void power(unsigned action) {
    powering = 1;
    puts("init: stopping services");
    sys_initctl(INIT_BROADCAST, NULL, 15);
    unsigned limit = now + 3;
    while (now < limit) wait_tick();
    sys_initctl(INIT_BROADCAST, NULL, 9);
    for (int i = 0; i < SERVICES; i++)
        if (services[i].present && services[i].action == 4) run_hook(&services[i]);
    limit = now + 2;
    while (now < limit) wait_tick();
    sys_sync();
    log_message("[  OK  ]", "Reached target Shutdown.", !quiet);
    puts(action == INIT_REBOOT ? "init: rebooting" : "init: powering off");
    int result = sys_power(action == INIT_REBOOT ? POWER_REBOOT : POWER_OFF);
    printf("init: power operation failed (%d)\n", result);
    for (;;) wait_tick();
}
int main(int argc, char **argv, char **envp) {
    (void)argc; (void)argv; (void)envp;
    if (sys_getpid() != 1 || sys_initctl(INIT_REGISTER, NULL, 0) < 0) return 1;
    sys_chdir("/");
    boot_started = milliseconds(); now = seconds(); quiet = cmdline_quiet();
    puts("AkaOS init started as PID 1");
    welcome();
    if (reload() < 0) {
        strcpy(services[0].id, "console"); strcpy(services[0].command, "/bin/sh");
        services[0].action = services[0].present = services[0].enabled = 1;
    }
    for (int i = 0; i < SERVICES; i++)
        if (services[i].present && services[i].action == 3) run_hook(&services[i]);
    log_message("[  OK  ]", "Reached target Basic System.", !quiet);
    sys_chdir("/root");
    int boot_complete = 0;
    for (;;) {
        now = seconds(); reap();
        for (int i = 0; i < SERVICES; i++) {
            struct service *s = &services[i];
            if (s->stopping && now >= s->stopping)
                sys_initctl(INIT_TREE, (void *)(uintptr_t)s->pid, 9);
            if (!s->present || !s->enabled || s->pid || s->stopping || s->due > now ||
                (s->action != 1 && (s->action != 2 || s->done))) continue;
            s->pid = launch(s->command); s->started = now;
            if (s->pid > 0) {
                s->launches++;
                log_service("[  OK  ]", "Started", s, ".", !quiet);
            }
            if (s->pid < 0) {
                s->pid = 0; s->due = now + 5;
                log_service("[FAILED]", "Failed to start", s, ".", !quiet);
            }
            dirty = 1;
        }
        if (!boot_complete) {
            int pending = 0;
            for (int i = 0; i < SERVICES; i++) {
                struct service *s = &services[i];
                if (s->present && s->enabled && s->action != 4 && !s->pid && !s->done)
                    pending = 1;
            }
            if (!pending) {
                boot_complete = 1;
                if (!quiet) {
                    char text[96];
                    unsigned used = append(text, 0, sizeof text, "AkaOS boot completed");
                    used = append(text, used, sizeof text,
                                  duration_text(milliseconds() - boot_started));
                    log_message("[  OK  ]", "Reached target Multi-User System.", 1);
                    log_message("", text, 1);
                }
            }
        }
        report();
        struct init_request req = {0};
        int result = sys_initctl(INIT_WAIT, &req, 0);
        if (result <= 0) continue;
        now = seconds();
        if (req.action == INIT_POWEROFF || req.action == INIT_REBOOT) power(req.action);
        else if (req.action == INIT_RELOAD) reload();
        else for (int i = 0; i < SERVICES; i++) {
            struct service *s = &services[i];
            if (!s->present || strcmp(s->id, req.name)) continue;
            s->enabled = req.action != INIT_STOP;
            s->done = 0; s->due = now; s->failures = 0;
            if (req.action != INIT_START) stop(s);
            dirty = 1;
        }
    }
}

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
    unsigned started, due, failures, stopping, launches;
    int present, enabled, done;
};
static struct service services[SERVICES], config[CONFIG_MAX];
static char buffer[8192];
static unsigned now;
static int dirty = 1;
static char *environment[] = {"PATH=/bin:/sbin:/usr/bin:/usr/sbin:/usr/local/bin",
    "HOME=/root", "USER=root", "LOGNAME=root", "SHELL=/bin/sh", "TERM=linux", NULL};
static unsigned seconds(void) {
    struct timespec ts = {0};
    sys_clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec;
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
            sys_initctl(INIT_TREE, (void *)(uintptr_t)pid, 9);
            s->pid = 0; s->status = status; s->done = 1;
            if (s->stopping || now - s->started >= 5) s->failures = 0;
            else if (s->failures < 5) s->failures++;
            s->due = now + (s->stopping ? 0 : (1u << s->failures));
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
    if (s->pid > 0) s->launches++;
    unsigned limit = now + 10;
    while (s->pid > 0 && now < limit) wait_tick();
    if (s->pid > 0) sys_initctl(INIT_TREE, (void *)(uintptr_t)s->pid, 9);
    s->done = 1;
}
static void power(unsigned action) {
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
    puts(action == INIT_REBOOT ? "init: rebooting" : "init: powering off");
    int result = sys_power(action == INIT_REBOOT ? POWER_REBOOT : POWER_OFF);
    printf("init: power operation failed (%d)\n", result);
    for (;;) wait_tick();
}
int main(int argc, char **argv, char **envp) {
    (void)argc; (void)argv; (void)envp;
    if (sys_getpid() != 1 || sys_initctl(INIT_REGISTER, NULL, 0) < 0) return 1;
    sys_chdir("/"); now = seconds();
    puts("AkaOS init started as PID 1");
    if (reload() < 0) {
        strcpy(services[0].id, "console"); strcpy(services[0].command, "/bin/sh");
        services[0].action = services[0].present = services[0].enabled = 1;
    }
    for (int i = 0; i < SERVICES; i++)
        if (services[i].present && services[i].action == 3) run_hook(&services[i]);
    sys_chdir("/root");
    for (;;) {
        now = seconds(); reap();
        for (int i = 0; i < SERVICES; i++) {
            struct service *s = &services[i];
            if (s->stopping && now >= s->stopping)
                sys_initctl(INIT_TREE, (void *)(uintptr_t)s->pid, 9);
            if (!s->present || !s->enabled || s->pid || s->stopping || s->due > now ||
                (s->action != 1 && (s->action != 2 || s->done))) continue;
            s->pid = launch(s->command); s->started = now;
            if (s->pid > 0) s->launches++;
            if (s->pid < 0) { s->pid = 0; s->due = now + 5; }
            dirty = 1;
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

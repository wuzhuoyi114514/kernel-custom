#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static const struct sockaddr_un outer = {
    .sun_family = AF_UNIX, .sun_path = "/tmp/wayland-compositor-0",
};

/* Stage4 pathname sockets live in the kernel, not in the ext2 directory. */
static int desktop_available(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int result = connect(fd, (const struct sockaddr *)&outer, sizeof outer);
    int error = errno;
    close(fd);
    if (!result) return 1;
    if (error == ECONNREFUSED || error == ENOENT) return 0;
    errno = error;
    return -1;
}

static int execute(char **args) {
    execv(args[0], args);
    perror(args[0]);
    return 126;
}

static pid_t start(char **args, const char *log) {
    pid_t child = fork();
    if (child < 0) perror("hyprland-stage4: fork");
    if (child != 0) return child;
    int fd = open(log, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) {
        perror(log);
        _exit(1);
    }
    if (fd > STDERR_FILENO) close(fd);
    _exit(execute(args));
}

static void stop(pid_t child) {
    if (child <= 0) return;
    kill(child, SIGTERM);
    for (int i = 0; i < 20; ++i) {
        pid_t result = waitpid(child, NULL, WNOHANG);
        if (result == child || (result < 0 && errno == ECHILD)) return;
        usleep(50000);
    }
    kill(child, SIGKILL);
    while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
}

static int session(char **args, const char *runtime, bool nested) {
    char desktop_log[64], hyprland_log[64];
    snprintf(desktop_log, sizeof desktop_log, "%s/desktop.log", runtime);
    snprintf(hyprland_log, sizeof hyprland_log, "%s/hyprland.log", runtime);

    int ready = desktop_available();
    if (ready < 0) {
        perror(outer.sun_path);
        return 1;
    }
    pid_t desktop = 0;
    if (!nested && ready) {
        fputs("hyprland-stage4: exit desktop first or run Hyprland --nested\n", stderr);
        return 1;
    }
    if (nested && !ready) {
        desktop = start((char *[]){"/usr/bin/desktop", NULL}, desktop_log);
        if (desktop < 0) return 1;
        for (int i = 0; i < 200; ++i) {
            if (waitpid(desktop, NULL, WNOHANG) == desktop) {
                fprintf(stderr, "hyprland-stage4: desktop exited, see %s\n", desktop_log);
                return 1;
            }
            ready = desktop_available();
            if (ready != 0) break;
            usleep(100000);
        }
        if (ready != 1) {
            if (ready < 0) perror(outer.sun_path);
            fprintf(stderr, "hyprland-stage4: desktop unavailable, see %s\n", desktop_log);
            stop(desktop);
            return 1;
        }
    }

    /* Stay in the foreground so the login shell cannot consume WM input. */
    fprintf(stderr, "hyprland-stage4: %s, log %s\n",
            !nested ? "direct GOP" : desktop ? "started desktop" : "using existing desktop", hyprland_log);
    pid_t hyprland = start(args, hyprland_log);
    if (hyprland < 0) {
        stop(desktop);
        return 1;
    }
    int status;
    pid_t finished;
    do finished = waitpid(-1, &status, 0); while (finished < 0 && errno == EINTR);
    if (finished < 0) perror("hyprland-stage4: wait");
    if (finished != desktop) stop(desktop);
    if (finished != hyprland) stop(hyprland);
    if (finished < 0) return 1;
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    if (code)
        fprintf(stderr, "hyprland-stage4: %s exited with status %d, see %s\n",
                finished == desktop ? "desktop" : "Hyprland", code,
                finished == desktop ? desktop_log : hyprland_log);
    return code;
}

int main(int argc, char **argv) {
    const char *home = getenv("HOME");
    if (!home || home[0] != '/') {
        fputs("hyprland-stage4: HOME must be an absolute path\n", stderr);
        return 1;
    }
    char runtime[32];
    snprintf(runtime, sizeof runtime, "/tmp/h-%u", (unsigned)geteuid());
    umask(077);
    if (mkdir(runtime, 0700) < 0 && errno != EEXIST) {
        perror(runtime);
        return 1;
    }
    struct stat st;
    if (lstat(runtime, &st) < 0 || !S_ISDIR(st.st_mode) ||
        st.st_uid != geteuid() || (st.st_mode & 0777) != 0700) {
        fprintf(stderr, "hyprland-stage4: %s must be a private directory owned by this user\n", runtime);
        return 1;
    }
    bool nested = argc > 1 && !strcmp(argv[1], "--nested");
    if (setenv("AQ_STAGE4_DIRECT", nested ? "0" : "1", 1) ||
        (nested ? setenv("WAYLAND_DISPLAY", outer.sun_path, 1) : unsetenv("WAYLAND_DISPLAY")) ||
        unsetenv("WAYLAND_SOCKET") ||
        setenv("AQ_STAGE4_SHM", "1", 1) || setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1) ||
        setenv("LANG", "C.UTF-8", 1) || setenv("LD_LIBRARY_PATH", "/opt/hyprland/lib", 1) ||
        setenv("XDG_RUNTIME_DIR", runtime, 1) ||
        setenv("HYPRLAND_NO_CRASHREPORTER", "1", 1)) {
        perror("hyprland-stage4: environment");
        return 1;
    }
    bool query = false, config = false;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (!strcmp(arg, "-c") || !strcmp(arg, "--config")) config = true;
        if (!strcmp(arg, "-v") || !strcmp(arg, "--version") || !strcmp(arg, "--version-json") ||
            !strcmp(arg, "-h") || !strcmp(arg, "--help") || !strcmp(arg, "--systeminfo") ||
            !strcmp(arg, "--verify-config")) query = true;
    }
    char **args = calloc((size_t)argc + 3, sizeof(*args));
    if (!args) {
        perror("hyprland-stage4: arguments");
        return 1;
    }
    int n = 0;
    args[n++] = "/opt/hyprland/Hyprland";
    if (!config) {
        args[n++] = "-c";
        args[n++] = "/etc/hypr/hyprland.lua";
    }
    for (int i = nested ? 2 : 1; i < argc; i++) args[n++] = argv[i];
    struct rlimit nofile;
    if (getrlimit(RLIMIT_NOFILE, &nofile) == 0)
        fprintf(stderr, "hyprland-stage4: RLIMIT_NOFILE soft=%llu hard=%llu\n",
                (unsigned long long)nofile.rlim_cur, (unsigned long long)nofile.rlim_max);
    if (query || geteuid() == 0) return execute(args);
    return session(args, runtime, nested);
}

/* Minimal su: authenticate with the target account and run its shell. */
#define _GNU_SOURCE
#include "userdb.h"

static void usage(void) {
    fprintf(stderr, "usage: su [-] [-c command] [-s shell] [user [args...]]\n");
}

int main(int argc, char **argv) {
    if (geteuid()) {
        fprintf(stderr, "su: not installed setuid root\n");
        return 1;
    }
    const char *target_shell = NULL, *command = NULL;
    int login_shell = 0, shell_argc = 0;
    char **shell_args = calloc((size_t)argc + 4, sizeof *shell_args);
    if (!shell_args) return 1;
    const char *target = NULL;
    int options = 1;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (options && (!strcmp(arg, "-h") || !strcmp(arg, "--help"))) { usage(); return 0; }
        if (options && !strcmp(arg, "--")) { options = 0; continue; }
        if (options && (!strcmp(arg, "-l") || !strcmp(arg, "-"))) { login_shell = 1; continue; }
        if (options && (!strcmp(arg, "-c") || !strcmp(arg, "-s")) && i + 1 < argc) {
            if (arg[1] == 'c') command = argv[++i];
            else target_shell = argv[++i];
            continue;
        }
        if (options && arg[0] == '-' && arg[1]) {
            fprintf(stderr, "su: invalid option %s\n", arg);
            usage();
            return 1;
        }
        if (!target) target = arg;
        else shell_args[shell_argc++] = (char *)arg;
    }
    if (!target) target = "root";
    struct udb_user user;
    if (!udb_user(target, &user)) {
        fprintf(stderr, "su: user '%s' does not exist\n", target);
        return 1;
    }
    if (getuid() != 0) {
        char password[128];
        int allowed = 0;
        for (int attempt = 0; attempt < 3; attempt++) {
            if (!udb_read_line("Password: ", password, sizeof password, 0)) break;
            if (udb_verify_password(user.name, password)) { allowed = 1; break; }
            fputs("su: Authentication failure\n", stderr);
        }
        explicit_bzero(password, sizeof password);
        if (!allowed) return 1;
    }
    const char *shell = target_shell ? target_shell : (user.shell[0] ? user.shell : "/bin/sh");
    if (udb_become(&user)) {
        perror("su: cannot change user");
        return 1;
    }
    if (login_shell && chdir(user.home)) {
        perror("su: cannot change directory");
        return 1;
    }
    clearenv();
    setenv("HOME", user.home, 1);
    setenv("USER", user.name, 1);
    setenv("LOGNAME", user.name, 1);
    setenv("SHELL", shell, 1);
    setenv("PATH", "/bin:/usr/bin:/sbin:/usr/sbin", 1);
    setenv("TERM", "linux", 1);
    char login_name[256];
    const char *base = strrchr(shell, '/');
    snprintf(login_name, sizeof login_name, "-%s", base ? base + 1 : shell);
    memmove(shell_args + (command ? 3 : 1), shell_args, (size_t)shell_argc * sizeof *shell_args);
    shell_args[0] = login_shell ? login_name : (char *)shell;
    if (command) { shell_args[1] = "-c"; shell_args[2] = (char *)command; }
    execv(shell, shell_args);
    perror("su: exec shell");
    return 1;
}

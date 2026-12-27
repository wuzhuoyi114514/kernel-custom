/* Local sudo supports full-command ALL rules for named users and groups. */
#define _GNU_SOURCE
#include "userdb.h"

static int authorized(const char *name) {
    size_t size;
    char *data = udb_read("/etc/sudoers", &size);
    if (!data) return 0;
    int allowed = 0;
    char *save = NULL;
    for (char *row = strtok_r(data, "\n", &save); row; row = strtok_r(NULL, "\n", &save)) {
        char *comment = strchr(row, '#');
        if (comment) *comment = 0;
        char *words = NULL;
        char *subject = strtok_r(row, " \t\r", &words);
        if (!subject) continue;
        char *hosts = strtok_r(NULL, " \t\r", &words);
        char *commands = strtok_r(NULL, " \t\r", &words);
        char *extra = strtok_r(NULL, " \t\r", &words);
        int match = subject[0] == '%' ? udb_in_group(name, subject + 1) : !strcmp(subject, name);
        if (!match) continue;
        if (!hosts || (strcmp(hosts, "ALL=(ALL:ALL)") && strcmp(hosts, "ALL=(ALL)")) ||
            !commands || strcmp(commands, "ALL") || extra) {
            fputs("sudo: unsupported matching sudoers rule\n", stderr);
            allowed = 0;
            break;
        }
        allowed = 1;
    }
    free(data);
    return allowed;
}

static void usage(void) {
    fprintf(stderr, "usage: sudo [-n] [-u user] command [args...]\n");
}

int main(int argc, char **argv) {
    if (geteuid()) {
        fprintf(stderr, "sudo: not installed setuid root\n");
        return 1;
    }
    const char *target_name = "root";
    int noninteractive = 0;
    int index = 1;
    for (; index < argc; index++) {
        const char *arg = argv[index];
        if (!strcmp(arg, "--")) { index++; break; }
        if (!strcmp(arg, "-u") && index + 1 < argc) { target_name = argv[++index]; continue; }
        if (!strcmp(arg, "-n")) { noninteractive = 1; continue; }
        if (!strcmp(arg, "-k")) continue;
        if (!strcmp(arg, "-h") || !strcmp(arg, "--help")) { usage(); return 0; }
        if (arg[0] == '-' && arg[1]) {
            fprintf(stderr, "sudo: invalid option %s\n", arg);
            return 1;
        }
        break;
    }
    if (index >= argc) { usage(); return 1; }
    struct udb_user invoker;
    int have_invoker = udb_user_by_uid(getuid(), &invoker);
    if (!have_invoker) {
        fprintf(stderr, "sudo: cannot find invoking account\n");
        return 1;
    }
    if (getuid() != 0) {
        if (!authorized(invoker.name)) {
            fprintf(stderr, "sudo: %s is not in the sudoers file\n", invoker.name);
            return 1;
        }
        if (noninteractive) {
            fprintf(stderr, "sudo: a password is required\n");
            return 1;
        }
        char password[128];
        int allowed = 0;
        for (int attempt = 0; attempt < 3; attempt++) {
            char prompt[128];
            snprintf(prompt, sizeof prompt, "[sudo] password for %s: ", invoker.name);
            if (!udb_read_line(prompt, password, sizeof password, 0)) break;
            if (udb_verify_password(invoker.name, password)) { allowed = 1; break; }
            fputs("Sorry, try again.\n", stderr);
        }
        explicit_bzero(password, sizeof password);
        if (!allowed) {
            fprintf(stderr, "sudo: authentication failure\n");
            return 1;
        }
    }
    struct udb_user target;
    if (!udb_user(target_name, &target)) {
        unsigned uid;
        if (!udb_number(target_name, &uid) || !udb_user_by_uid(uid, &target)) {
            fprintf(stderr, "sudo: unknown user %s\n", target_name);
            return 1;
        }
    }
    char term[64] = "linux";
    const char *old_term = getenv("TERM");
    if (old_term) snprintf(term, sizeof term, "%s", old_term);
    char uid_text[16], gid_text[16];
    snprintf(uid_text, sizeof uid_text, "%u", invoker.uid);
    snprintf(gid_text, sizeof gid_text, "%u", invoker.gid);
    const char *shell = target.shell[0] ? target.shell : "/bin/sh";
    clearenv();
    setenv("HOME", target.home, 1);
    setenv("USER", target.name, 1);
    setenv("LOGNAME", target.name, 1);
    setenv("SHELL", shell, 1);
    setenv("PATH", "/bin:/usr/bin:/sbin:/usr/sbin", 1);
    setenv("TERM", term, 1);
    setenv("SUDO_USER", invoker.name, 1);
    setenv("SUDO_UID", uid_text, 1);
    setenv("SUDO_GID", gid_text, 1);
    if (udb_become(&target)) {
        perror("sudo: cannot change user");
        return 1;
    }
    execvp(argv[index], argv + index);
    perror("sudo: command");
    return 1;
}

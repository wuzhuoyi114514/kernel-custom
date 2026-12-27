/* Change an account password.  The image marks this program setuid root so a
 * normal user can update their own entry in the root-only shadow file. */
#define _GNU_SOURCE
#include "userdb.h"

static int update(const char *name, int lock, int unlock) {
    struct udb_user user;
    if (!udb_user(name, &user)) {
        fprintf(stderr, "passwd: user '%s' does not exist\n", name);
        return 1;
    }
    int self = user.uid == getuid();
    if (!self && getuid()) {
        fprintf(stderr, "passwd: permission denied\n");
        return 1;
    }
    if ((lock || unlock) && getuid()) {
        fputs("passwd: only root may lock or unlock accounts\n", stderr);
        return 1;
    }
    if (udb_lock()) {
        fputs("passwd: account files are busy\n", stderr);
        return 1;
    }
    char hash[256] = {0};
    int have = udb_shadow_hash(name, hash, sizeof hash) == 0;
    if (lock || unlock) {
        if (!have) { fputs("passwd: cannot read shadow entry\n", stderr); return 1; }
        char next[258];
        if (lock) {
            if (hash[0] == '!') return 0;
            snprintf(next, sizeof next, "!%s", hash);
        } else {
            if (hash[0] != '!') return 0;
            if (hash[1] != '$') {
                fputs("passwd: set a password before unlocking this account\n", stderr);
                return 1;
            }
            snprintf(next, sizeof next, "%s", hash + 1);
        }
        if (udb_set_hash(name, next)) {
            fprintf(stderr, "passwd: cannot update shadow file\n");
            return 1;
        }
        return 0;
    }
    if (self && geteuid() == 0 && getuid() != 0) {
        if (!have || hash[0] != '$') {
            fprintf(stderr, "passwd: account is locked\n");
            return 1;
        }
        char current[128];
        if (!udb_read_line("Current password: ", current, sizeof current, 0) ||
            !udb_verify_password(name, current)) {
            explicit_bzero(current, sizeof current);
            fprintf(stderr, "passwd: authentication failure\n");
            return 1;
        }
        explicit_bzero(current, sizeof current);
    }
    char first[128], again[128];
    if (!udb_read_line("New password: ", first, sizeof first, 0)) {
        fprintf(stderr, "passwd: password unchanged\n");
        return 1;
    }
    if (strlen(first) < 8) {
        explicit_bzero(first, sizeof first);
        fprintf(stderr, "passwd: password must be at least 8 characters\n");
        return 1;
    }
    if (!udb_read_line("Retype new password: ", again, sizeof again, 0) || strcmp(first, again)) {
        explicit_bzero(first, sizeof first);
        explicit_bzero(again, sizeof again);
        fprintf(stderr, "passwd: passwords do not match\n");
        return 1;
    }
    int result = udb_set_password(name, first);
    explicit_bzero(first, sizeof first);
    explicit_bzero(again, sizeof again);
    if (result) {
        fprintf(stderr, "passwd: cannot update shadow file\n");
        return 1;
    }
    printf("passwd: password updated successfully\n");
    return 0;
}

int main(int argc, char **argv) {
    if (geteuid()) { fputs("passwd: not installed setuid root\n", stderr); return 1; }
    int lock = 0, unlock = 0;
    int index = 1;
    for (; index < argc && argv[index][0] == '-' && argv[index][1]; index++) {
        if (!strcmp(argv[index], "-l")) lock = 1;
        else if (!strcmp(argv[index], "-u")) unlock = 1;
        else if (!strcmp(argv[index], "-h") || !strcmp(argv[index], "--help")) {
            puts("usage: passwd [-l|-u] [user]");
            return 0;
        } else {
            fprintf(stderr, "passwd: invalid option %s\n", argv[index]);
            return 1;
        }
    }
    if (lock && unlock) {
        fprintf(stderr, "passwd: -l and -u are mutually exclusive\n");
        return 1;
    }
    if (argc - index > 1) {
        fprintf(stderr, "usage: passwd [-l|-u] [user]\n");
        return 1;
    }
    if (index < argc) return update(argv[index], lock, unlock);
    struct udb_user self;
    if (!udb_user_by_uid(getuid(), &self)) {
        fprintf(stderr, "passwd: cannot find current account\n");
        return 1;
    }
    return update(self.name, lock, unlock);
}

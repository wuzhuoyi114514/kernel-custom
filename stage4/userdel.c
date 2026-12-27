/* Remove an account, group memberships and optionally its home. */
#define _GNU_SOURCE
#include "userdb.h"

static int safe_home(const struct udb_user *user) {
    if (strncmp(user->home, "/home/", 6) || !user->home[6]) return 0;
    char resolved[4096];
    if (!realpath(user->home, resolved)) return errno == ENOENT;
    struct stat st;
    if (strcmp(user->home, resolved) || lstat(resolved, &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid != user->uid) return 0;
    size_t size;
    char *data = udb_read(UDB_PASSWD, &size);
    if (!data) return 0;
    int safe = 1;
    char *save = NULL;
    for (char *row = strtok_r(data, "\n", &save); row; row = strtok_r(NULL, "\n", &save)) {
        struct udb_user other;
        if (udb_parse_user(row, &other) && strcmp(user->name, other.name) &&
            !strncmp(other.home, resolved, strlen(resolved)) &&
            (!other.home[strlen(resolved)] || other.home[strlen(resolved)] == '/')) safe = 0;
    }
    free(data);
    return safe;
}
static int remove_memberships(const struct udb_user *user, const char *original) {
    char *data = strdup(original), *save = NULL;
    if (!data) return -1;
    int result = 0;
    for (char *row = strtok_r(data, "\n", &save); row; row = strtok_r(NULL, "\n", &save)) {
        struct udb_group group;
        if (!udb_parse_group(row, &group)) continue;
        int member = udb_member(group.members, user->name);
        char members[512] = {0}, *member_save = NULL;
        for (char *part = strtok_r(group.members, ", \t", &member_save); part;
             part = strtok_r(NULL, ", \t", &member_save)) {
            if (!*part || !strcmp(part, user->name)) continue;
            if (members[0]) strcat(members, ",");
            strcat(members, part);
        }
        int private = !strcmp(group.name, user->name) && group.gid == user->gid && !members[0];
        if (private) {
            size_t size;
            char *users = udb_read(UDB_PASSWD, &size), *next = NULL;
            if (!users) { result = -1; break; }
            for (char *line = strtok_r(users, "\n", &next); line; line = strtok_r(NULL, "\n", &next)) {
                struct udb_user other;
                if (udb_parse_user(line, &other) && other.gid == group.gid) private = 0;
            }
            free(users);
        }
        if (private) result = udb_remove(UDB_GROUP, group.name);
        else if (member) {
            char line[640];
            snprintf(line, sizeof line, "%s:x:%u:%s", group.name, group.gid, members);
            result = udb_replace_line(UDB_GROUP, group.name, line);
        }
        if (result) break;
    }
    free(data);
    return result;
}
int main(int argc, char **argv) {
    if (geteuid()) { fputs("userdel: permission denied\n", stderr); return 1; }
    int remove = 0, option;
    if (argc == 2 && !strcmp(argv[1], "--help")) { puts("usage: userdel [-r] user"); return 0; }
    while ((option = getopt(argc, argv, "rh")) != -1) {
        if (option == 'r') remove = 1;
        else { puts("usage: userdel [-r] user"); return option != 'h'; }
    }
    if (optind != argc - 1) { fputs("usage: userdel [-r] user\n", stderr); return 1; }
    struct udb_transaction tx;
    if (udb_begin(&tx)) { fputs("userdel: account files are unavailable or busy\n", stderr); return 1; }
    struct udb_user user;
    if (!udb_user(argv[optind], &user) || !user.uid) {
        fputs("userdel: user does not exist or is root\n", stderr); udb_finish(&tx, 0); return 1;
    }
    if (remove && !safe_home(&user)) {
        fputs("userdel: home must be an unshared directory owned by the user under /home\n", stderr);
        udb_finish(&tx, 0); return 1;
    }
    if (udb_remove(UDB_PASSWD, user.name) || udb_remove(UDB_SHADOW, user.name) ||
        remove_memberships(&user, tx.data[2])) {
        fputs("userdel: cannot update account files\n", stderr); udb_finish(&tx, 1); return 1;
    }
    udb_finish(&tx, 0);
    if (remove && udb_remove_tree(user.home)) { perror("userdel: remove home"); return 1; }
    return 0;
}

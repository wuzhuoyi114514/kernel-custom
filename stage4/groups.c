/* Print the groups of one or more accounts from /etc/group. */
#define _GNU_SOURCE
#include "userdb.h"

static int show(const char *name) {
    struct udb_user user;
    if (!udb_user(name, &user)) {
        fprintf(stderr, "groups: '%s': no such user\n", name);
        return 1;
    }
    printf("%s :", user.name);
    struct udb_group primary;
    if (udb_group_by_gid(user.gid, &primary)) printf(" %s", primary.name);
    else printf(" %u", user.gid);
    size_t size;
    char *data = udb_read(UDB_GROUP, &size);
    if (data) {
        char *save = NULL;
        for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            struct udb_group group;
            udb_trim(line);
            if (!udb_parse_group(line, &group) || group.gid == user.gid) continue;
            if (udb_member(group.members, user.name)) printf(" %s", group.name);
        }
        free(data);
    }
    putchar('\n');
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        int failed = 0;
        for (int i = 1; i < argc; i++) failed |= show(argv[i]);
        return failed;
    }
    gid_t ids[UDB_MAX_GROUPS + 1];
    ids[0] = getegid();
    int count = getgroups(UDB_MAX_GROUPS, ids + 1);
    if (count < 0) { perror("groups"); return 1; }
    int printed = 0;
    for (int i = 0; i <= count; i++) {
        int j;
        for (j = 0; j < i && ids[j] != ids[i]; j++) {}
        if (j < i) continue;
        if (printed++) putchar(' ');
        struct udb_group group;
        if (udb_group_by_gid(ids[i], &group)) fputs(group.name, stdout);
        else printf("%u", (unsigned)ids[i]);
    }
    putchar('\n');
    return 0;
}

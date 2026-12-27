/* Add a local account with a locked password and optional home. */
#define _GNU_SOURCE
#include "userdb.h"

static void usage(void) {
    puts("usage: useradd [-m] [-u uid] [-g group] [-G groups] [-d home] [-s shell] [-c comment] name");
}
static int find_group(const char *name, struct udb_group *group) {
    unsigned gid;
    return udb_number(name, &gid) ? udb_group_by_gid(gid, group) : udb_group(name, group);
}
static int field(const char *text, size_t cap, int path) {
    return strlen(text) < cap && !strpbrk(text, ":\r\n") && (!path || text[0] == '/');
}
int main(int argc, char **argv) {
    if (geteuid()) { fputs("useradd: permission denied\n", stderr); return 1; }
    const char *home = NULL, *shell = "/bin/sh", *comment = "", *primary = NULL, *extra = NULL;
    unsigned uid = 0;
    int create_home = 0, have_uid = 0, option;
    if (argc == 2 && !strcmp(argv[1], "--help")) { usage(); return 0; }
    while ((option = getopt(argc, argv, "mMu:g:G:d:s:c:h")) != -1) {
        switch (option) {
        case 'm': create_home = 1; break;
        case 'M': create_home = 0; break;
        case 'u':
            if (!udb_number(optarg, &uid) || uid < 1000) {
                fputs("useradd: uid must be between 1000 and 65534\n", stderr); return 1;
            }
            have_uid = 1;
            break;
        case 'g': primary = optarg; break;
        case 'G': extra = optarg; break;
        case 'd': home = optarg; break;
        case 's': shell = optarg; break;
        case 'c': comment = optarg; break;
        case 'h': usage(); return 0;
        default: usage(); return 1;
        }
    }
    if (optind != argc - 1) { usage(); return 1; }
    const char *name = argv[optind];
    if (!udb_valid_name(name)) { fputs("useradd: invalid user name\n", stderr); return 1; }
    char default_home[256];
    snprintf(default_home, sizeof default_home, "/home/%s", name);
    if (!home) home = default_home;
    if (!field(home, 256, 1) || !field(shell, 128, 1) || !field(comment, 128, 0) ||
        access(shell, X_OK)) {
        fputs("useradd: invalid account field or unavailable shell\n", stderr); return 1;
    }
    struct udb_transaction tx;
    if (udb_begin(&tx)) { fputs("useradd: account files are unavailable or busy\n", stderr); return 1; }
    int result = 1, changed = 0, made_home = 0;
    if (udb_user(name, NULL)) { fputs("useradd: user already exists\n", stderr); goto done; }
    if (!have_uid) uid = udb_next_id(0);
    if (uid > 65534 || udb_id_used(0, uid)) { fputs("useradd: uid unavailable\n", stderr); goto done; }
    struct udb_group group, groups[UDB_MAX_GROUPS];
    unsigned gid, count = 0;
    int new_group = 0;
    if (primary) {
        if (!find_group(primary, &group)) { fputs("useradd: primary group does not exist\n", stderr); goto done; }
        gid = group.gid;
    } else {
        if (udb_group(name, &group)) { fputs("useradd: group already exists, use -g\n", stderr); goto done; }
        gid = udb_id_used(1, uid) ? udb_next_id(1) : uid;
        if (gid > 65534) { fputs("useradd: no free gid\n", stderr); goto done; }
        new_group = 1;
    }
    if (extra && *extra) {
        char *copy = strdup(extra), *at = copy, *part;
        if (!copy) goto done;
        while ((part = strsep(&at, ","))) {
            if (count == UDB_MAX_GROUPS - 1 || !find_group(part, &groups[count])) {
                free(copy); fputs("useradd: invalid supplementary groups\n", stderr); goto done;
            }
            if (!udb_member(groups[count].members, name) &&
                strlen(groups[count].members) + strlen(name) + 2 > sizeof groups[count].members) {
                free(copy); fputs("useradd: group member list is full\n", stderr); goto done;
            }
            count++;
        }
        free(copy);
    }
    struct stat st;
    if (create_home && !stat(home, &st)) {
        if (!S_ISDIR(st.st_mode)) { fputs("useradd: home is not a directory\n", stderr); goto done; }
        fprintf(stderr, "useradd: existing home %s retained\n", home);
    } else if (create_home) {
        if (errno != ENOENT || mkdir(home, 0700)) { perror("useradd: create home"); goto done; }
        made_home = 1;
        if (chown(home, uid, gid)) { perror("useradd: home owner"); goto done; }
    }
    changed = 1;
    char row[1024];
    if (new_group) {
        snprintf(row, sizeof row, "%s:x:%u:", name, gid);
        if (udb_append(UDB_GROUP, row)) goto write_failed;
    }
    for (unsigned i = 0; i < count; i++) {
        /* Re-read a group repeated in -G so membership is added only once. */
        if (!udb_group(groups[i].name, &group)) goto write_failed;
        if (udb_member(group.members, name)) continue;
        snprintf(row, sizeof row, "%s:x:%u:%s%s%s", group.name, group.gid, group.members,
                 group.members[0] ? "," : "", name);
        if (udb_replace_line(UDB_GROUP, group.name, row)) goto write_failed;
    }
    snprintf(row, sizeof row, "%s:!", name);
    if (udb_append(UDB_SHADOW, row)) goto write_failed;
    snprintf(row, sizeof row, "%s:x:%u:%u:%s:%s:%s", name, uid, gid, comment, home, shell);
    if (udb_append(UDB_PASSWD, row)) goto write_failed;
    result = 0;
    goto done;
write_failed:
    fputs("useradd: cannot update account files\n", stderr);
done:
    udb_finish(&tx, result && changed);
    if (result && made_home && rmdir(home)) perror("useradd: remove incomplete home");
    return result;
}

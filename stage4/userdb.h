/* Shared account-file helpers for the Stage4 user commands.  The files stay
 * line-oriented like the rest of the system; no NSS modules or PAM are used. */
#ifndef AKAOS_USERDB_H
#define AKAOS_USERDB_H
#define _GNU_SOURCE
#include <crypt.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>

#define UDB_PASSWD "/etc/passwd"
#define UDB_SHADOW "/etc/shadow"
#define UDB_GROUP  "/etc/group"
#define UDB_PATH   512
#define UDB_MAX_GROUPS 32
#define UDB_LOCK "/etc/.pwd.lock"

static int udb_lock_fd = -1;
static inline void udb_unlock(void) {
    if (udb_lock_fd >= 0) {
        unlink(UDB_LOCK);
        close(udb_lock_fd);
        udb_lock_fd = -1;
    }
}
static inline int udb_lock(void) {
    udb_lock_fd = open(UDB_LOCK, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (udb_lock_fd < 0) return -1;
    if (atexit(udb_unlock)) { udb_unlock(); return -1; }
    return 0;
}

struct udb_user {
    char name[64], gecos[128], home[256], shell[128];
    unsigned uid, gid;
};
struct udb_group {
    char name[64], members[512];
    unsigned gid;
};

static inline void udb_trim(char *text) {
    size_t len = strlen(text);
    while (len && (text[len-1] == '\n' || text[len-1] == '\r' ||
                   text[len-1] == ' ' || text[len-1] == '\t'))
        text[--len] = 0;
}
static inline int udb_split(char *line, char *field[], int max) {
    int count = 0;
    field[count++] = line;
    for (char *p = line; *p; p++)
        if (*p == ':' && count < max) {
            *p = 0;
            field[count++] = p + 1;
        }
    return count;
}
static inline char *udb_read(const char *path, size_t *size) {
    FILE *fp = fopen(path, "r");
    if (!fp) return NULL;
    struct stat st;
    if (fstat(fileno(fp), &st) || !S_ISREG(st.st_mode) || st.st_uid ||
        (st.st_mode & 022) || (!strcmp(path, UDB_SHADOW) && (st.st_mode & 077))) {
        fclose(fp);
        errno = EACCES;
        return NULL;
    }
    long length;
    if (fseek(fp, 0, SEEK_END) || (length = ftell(fp)) < 0 || fseek(fp, 0, SEEK_SET)) {
        fclose(fp);
        return NULL;
    }
    char *data = malloc((size_t)length + 1);
    if (!data) { fclose(fp); return NULL; }
    size_t got = fread(data, 1, (size_t)length, fp);
    fclose(fp);
    if (got != (size_t)length) { free(data); return NULL; }
    data[length] = 0;
    *size = (size_t)length;
    return data;
}
static inline int udb_write(const char *path, const char *data, size_t size) {
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode) || st.st_uid || (st.st_mode & 022)) return -1;
    mode_t mode = !strcmp(path, UDB_SHADOW) ? 0600 : st.st_mode & 0777;
    char tmp[UDB_PATH];
    if (snprintf(tmp, sizeof tmp, "%s.XXXXXX", path) >= (int)sizeof tmp) return -1;
    int fd = mkstemp(tmp);
    if (fd < 0) return -1;
    size_t done = 0;
    int ok = !fchown(fd, st.st_uid, st.st_gid) && !fchmod(fd, mode);
    while (ok && done < size) {
        ssize_t n = write(fd, data + done, size - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = 0; break; }
        done += (size_t)n;
    }
    if (ok && fsync(fd)) ok = 0;
    if (close(fd)) ok = 0;
    if (!ok || rename(tmp, path)) { unlink(tmp); return -1; }
    return 0;
}
/* Writers serialize their read/modify/write sequence and restore earlier files
 * if a later update fails. Each published file is replaced by rename. */
struct udb_transaction {
    char *data[3];
    size_t size[3];
};
static const char *const udb_files[] = {UDB_PASSWD, UDB_SHADOW, UDB_GROUP};
static inline void udb_finish(struct udb_transaction *tx, int rollback) {
    for (unsigned i = 0; i < 3; i++) {
        if (tx->data[i] && rollback && udb_write(udb_files[i], tx->data[i], tx->size[i]))
            fprintf(stderr, "cannot restore %s\n", udb_files[i]);
        free(tx->data[i]);
        tx->data[i] = NULL;
    }
}
static inline int udb_begin(struct udb_transaction *tx) {
    memset(tx, 0, sizeof *tx);
    if (udb_lock()) return -1;
    for (unsigned i = 0; i < 3; i++) {
        tx->data[i] = udb_read(udb_files[i], &tx->size[i]);
        if (!tx->data[i]) { udb_finish(tx, 0); return -1; }
    }
    return 0;
}
static inline int udb_number(const char *text, unsigned *value) {
    if (!text[0]) return 0;
    unsigned n = 0;
    for (; *text; text++) {
        if (*text < '0' || *text > '9') return 0;
        n = n * 10 + (unsigned)(*text - '0');
        if (n > 65534) return 0;
    }
    *value = n;
    return 1;
}
static inline int udb_parse_user(char *line, struct udb_user *user) {
    char *field[7];
    if (udb_split(line, field, 7) < 7) return 0;
    if (strlen(field[0]) >= sizeof user->name || strlen(field[4]) >= sizeof user->gecos ||
        strlen(field[5]) >= sizeof user->home || strlen(field[6]) >= sizeof user->shell)
        return 0;
    unsigned uid, gid;
    if (!udb_number(field[2], &uid) || !udb_number(field[3], &gid) ||
        !field[0][0] || field[5][0] != '/' || field[6][0] != '/') return 0;
    strcpy(user->name, field[0]);
    strcpy(user->gecos, field[4]);
    strcpy(user->home, field[5]);
    strcpy(user->shell, field[6]);
    user->uid = (unsigned)uid;
    user->gid = (unsigned)gid;
    return 1;
}
static inline int udb_parse_group(char *line, struct udb_group *group) {
    char *field[4];
    if (udb_split(line, field, 4) < 4) return 0;
    if (strlen(field[0]) >= sizeof group->name || strlen(field[3]) >= sizeof group->members) return 0;
    unsigned gid;
    if (!udb_number(field[2], &gid) || !field[0][0]) return 0;
    strcpy(group->name, field[0]);
    strcpy(group->members, field[3]);
    group->gid = (unsigned)gid;
    return 1;
}
static inline int udb_user(const char *name, struct udb_user *out) {
    size_t size;
    char *data = udb_read(UDB_PASSWD, &size);
    if (!data) return 0;
    int found = 0;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        struct udb_user user;
        udb_trim(line);
        if (udb_parse_user(line, &user) && (!name || !strcmp(user.name, name))) {
            if (out) *out = user;
            found = 1;
            break;
        }
    }
    free(data);
    return found;
}
static inline int udb_user_by_uid(unsigned uid, struct udb_user *out) {
    size_t size;
    char *data = udb_read(UDB_PASSWD, &size);
    if (!data) return 0;
    int found = 0;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        struct udb_user user;
        udb_trim(line);
        if (udb_parse_user(line, &user) && user.uid == uid) {
            *out = user;
            found = 1;
            break;
        }
    }
    free(data);
    return found;
}
static inline int udb_group(const char *name, struct udb_group *out) {
    size_t size;
    char *data = udb_read(UDB_GROUP, &size);
    if (!data) return 0;
    int found = 0;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        struct udb_group group;
        udb_trim(line);
        if (udb_parse_group(line, &group) && (!name || !strcmp(group.name, name))) {
            if (out) *out = group;
            found = 1;
            break;
        }
    }
    free(data);
    return found;
}
static inline int udb_group_by_gid(unsigned gid, struct udb_group *out) {
    size_t size;
    char *data = udb_read(UDB_GROUP, &size);
    if (!data) return 0;
    int found = 0;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        struct udb_group group;
        udb_trim(line);
        if (udb_parse_group(line, &group) && group.gid == gid) {
            if (out) *out = group;
            found = 1;
            break;
        }
    }
    free(data);
    return found;
}
static inline int udb_member(const char *members, const char *name) {
    size_t want = strlen(name);
    for (const char *p = members; *p;) {
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        const char *start = p;
        while (*p && *p != ',' && *p != ' ' && *p != '\t') p++;
        if ((size_t)(p - start) == want && !memcmp(start, name, want)) return 1;
    }
    return 0;
}
static inline int udb_in_group(const char *user, const char *group) {
    struct udb_group entry;
    struct udb_user account;
    return udb_group(group, &entry) &&
           (udb_member(entry.members, user) || (udb_user(user, &account) && account.gid == entry.gid));
}
static inline int udb_append(const char *path, const char *line) {
    size_t size = 0;
    char *data = udb_read(path, &size);
    if (!data) return -1;
    size_t add = strlen(line);
    char *next = malloc(size + add + 2);
    if (!next) { free(data); return -1; }
    if (data) memcpy(next, data, size);
    free(data);
    size_t used = size;
    if (used && next[used-1] != '\n') next[used++] = '\n';
    memcpy(next + used, line, add);
    used += add;
    next[used++] = '\n';
    int result = udb_write(path, next, used);
    free(next);
    return result;
}
static inline int udb_remove(const char *path, const char *name) {
    size_t size;
    char *data = udb_read(path, &size);
    if (!data) return -1;
    char *out = malloc(size + 1);
    if (!out) { free(data); return -1; }
    size_t used = 0, want = strlen(name);
    for (const char *line = data; *line;) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) + 1 : strlen(line);
        const char *colon = memchr(line, ':', len);
        size_t field = colon ? (size_t)(colon - line) : len;
        if (field != want || memcmp(line, name, want)) {
            memcpy(out + used, line, len);
            used += len;
        }
        line += len;
    }
    int result = udb_write(path, out, used);
    free(out);
    free(data);
    return result;
}
static inline int udb_replace_line(const char *path, const char *name, const char *line) {
    size_t size;
    char *data = udb_read(path, &size);
    if (!data) return -1;
    char *out = malloc(size + strlen(line) + 2);
    if (!out) { free(data); return -1; }
    size_t used = 0, want = strlen(name);
    int found = 0;
    for (const char *at = data; *at;) {
        const char *end = strchr(at, '\n');
        size_t len = end ? (size_t)(end - at) + 1 : strlen(at);
        const char *colon = memchr(at, ':', len);
        size_t field = colon ? (size_t)(colon - at) : len;
        if (field == want && !memcmp(at, name, want)) {
            if (found) { at += len; continue; }
            memcpy(out + used, line, strlen(line));
            used += strlen(line);
            out[used++] = '\n';
            found = 1;
        } else {
            memcpy(out + used, at, len);
            used += len;
        }
        at += len;
    }
    if (!found) {
        if (used && out[used-1] != '\n') out[used++] = '\n';
        memcpy(out + used, line, strlen(line));
        used += strlen(line);
        out[used++] = '\n';
    }
    int result = udb_write(path, out, used);
    free(out);
    free(data);
    return result;
}
static inline unsigned udb_next_id(int group) {
    size_t size;
    char *data = udb_read(group ? UDB_GROUP : UDB_PASSWD, &size);
    unsigned highest = 999;
    if (data) {
        char *save = NULL;
        for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *field[7];
            udb_trim(line);
            int count = udb_split(line, field, 7);
            if (count < 3) continue;
            char *end;
            unsigned long id = strtoul(field[2], &end, 10);
            if (!*end && id <= 65534 && id > highest) highest = (unsigned)id;
        }
        free(data);
    }
    return highest + 1;
}
static inline int udb_id_used(int group, unsigned id) {
    size_t size;
    char *data = udb_read(group ? UDB_GROUP : UDB_PASSWD, &size);
    if (!data) return 0;
    int used = 0;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *field[7];
        udb_trim(line);
        if (udb_split(line, field, 7) < 3) continue;
        char *end;
        unsigned long value = strtoul(field[2], &end, 10);
        if (!*end && value == id) { used = 1; break; }
    }
    free(data);
    return used;
}
static inline int udb_valid_name(const char *name) {
    if (!name[0] || strlen(name) >= 32) return 0;
    if (!((name[0] >= 'a' && name[0] <= 'z') || name[0] == '_')) return 0;
    for (const char *p = name; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-'))
            return 0;
    return 1;
}
static inline int udb_password_hash(const char *password, char *hash, size_t cap) {
    char random[32];
    char salt[CRYPT_GENSALT_OUTPUT_SIZE];
    if (getrandom(random, sizeof random, 0) != (ssize_t)sizeof random ||
        !crypt_gensalt_rn("$6$", 10000, random, sizeof random, salt, sizeof salt))
        return -1;
    char *result = crypt(password, salt);
    if (!result || strncmp(result, "$6$", 3) || strlen(result) >= cap) return -1;
    strcpy(hash, result);
    return 0;
}
static inline int udb_shadow_hash(const char *name, char *hash, size_t cap) {
    size_t size;
    char *data = udb_read(UDB_SHADOW, &size);
    if (!data) return -1;
    int result = -1;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        udb_trim(line);
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        if (strcmp(line, name)) continue;
        char *end = strchr(colon + 1, ':');
        if (end) *end = 0;
        if (strlen(colon + 1) >= cap) break;
        strcpy(hash, colon + 1);
        result = 0;
        break;
    }
    free(data);
    return result;
}
static inline int udb_verify_password(const char *name, const char *password) {
    char hash[256];
    if (udb_shadow_hash(name, hash, sizeof hash) || hash[0] != '$') return 0;
    char *result = crypt(password, hash);
    if (!result || strlen(result) != strlen(hash)) return 0;
    unsigned diff = 0;
    for (size_t i = 0; hash[i]; i++) diff |= (unsigned char)(hash[i] ^ result[i]);
    return diff == 0;
}
static inline int udb_set_hash(const char *name, const char *hash) {
    size_t size;
    char *data = udb_read(UDB_SHADOW, &size);
    if (!data) return -1;
    int result = -1;
    char *save = NULL;
    for (char *row = strtok_r(data, "\n", &save); row; row = strtok_r(NULL, "\n", &save)) {
        char *first = strchr(row, ':');
        if (!first || (size_t)(first - row) != strlen(name) || memcmp(row, name, strlen(name))) continue;
        const char *tail = strchr(first + 1, ':');
        char *line = malloc(strlen(name) + strlen(hash) + (tail ? strlen(tail) : 0) + 2);
        if (!line) break;
        sprintf(line, "%s:%s%s", name, hash, tail ? tail : "");
        result = udb_replace_line(UDB_SHADOW, name, line);
        free(line);
        break;
    }
    free(data);
    return result;
}
static inline int udb_set_password(const char *name, const char *password) {
    char hash[256];
    if (udb_password_hash(password, hash, sizeof hash)) return -1;
    return udb_set_hash(name, hash);
}
static inline int udb_read_line(const char *prompt, char *buffer, size_t cap, int echo) {
    buffer[0] = 0;
    int fd = open("/dev/tty", O_RDWR | O_CLOEXEC);
    if (fd < 0) return 0;
    struct termios saved, raw;
    if (tcgetattr(fd, &saved)) { close(fd); return 0; }
    raw = saved;
    raw.c_lflag &= ~(ECHO | ICANON);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(fd, TCSANOW, &raw)) { close(fd); return 0; }
    dprintf(fd, "%s", prompt);
    size_t len = 0;
    int overflow = 0;
    for (;;) {
        char ch;
        ssize_t n = read(fd, &ch, 1);
        if (n < 0 && errno == EINTR) continue;
        if (n != 1) { overflow = 1; break; }
        if (ch == '\n' || ch == '\r') break;
        if (ch == 8 || ch == 127) {
            if (len) { len--; if (echo) write(fd, "\b \b", 3); }
        } else if (ch >= 32 && ch <= 126) {
            if (len + 1 >= cap) overflow = 1;
            else { buffer[len++] = ch; if (echo) write(fd, &ch, 1); }
        }
    }
    write(fd, "\n", 1);
    tcsetattr(fd, TCSANOW, &saved);
    close(fd);
    buffer[len] = 0;
    return !overflow && len;
}
static inline int udb_become(const struct udb_user *user) {
    gid_t groups[UDB_MAX_GROUPS] = {user->gid};
    size_t count = 1, size;
    char *data = udb_read(UDB_GROUP, &size);
    if (!data) return -1;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        struct udb_group group;
        if (!udb_parse_group(line, &group) || !udb_member(group.members, user->name)) continue;
        size_t i;
        for (i = 0; i < count && groups[i] != group.gid; i++) {}
        if (i < count) continue;
        if (count == UDB_MAX_GROUPS) { free(data); errno = E2BIG; return -1; }
        groups[count++] = group.gid;
    }
    free(data);
    return setgroups(count, groups) || setgid(user->gid) || setuid(user->uid) ? -1 : 0;
}
static inline int udb_remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st)) return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(st.st_mode)) return unlink(path);
    DIR *dir = opendir(path);
    if (!dir) return -1;
    int failed = 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        char child[UDB_PATH];
        if (snprintf(child, sizeof child, "%s/%s", path, entry->d_name) >= (int)sizeof child) {
            failed = 1;
            continue;
        }
        if (udb_remove_tree(child)) failed = 1;
    }
    closedir(dir);
    if (rmdir(path)) failed = 1;
    return failed ? -1 : 0;
}
#endif

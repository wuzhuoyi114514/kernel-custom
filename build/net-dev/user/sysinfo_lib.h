#ifndef USER_SYSINFO_LIB_H
#define USER_SYSINFO_LIB_H

#include <syscall.h>
#include <fcntl.h>

/* Small, allocation-free helpers shared by the /proc utilities. */
static inline unsigned si_length(const char *s) {
    unsigned n = 0;
    while (s[n]) n++;
    return n;
}

static inline int si_equal(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static inline const char *si_find(const char *text, const char *needle) {
    for (; *text; text++) {
        unsigned i = 0;
        while (needle[i] && text[i] == needle[i]) i++;
        if (!needle[i]) return text;
    }
    return 0;
}

static inline int si_write(int fd, const char *text, unsigned size) {
    unsigned done = 0;
    while (done < size) {
        int n = sys_write(fd, text + done, size - done);
        if (n <= 0 || (unsigned)n > size - done) return -1;
        done += (unsigned)n;
    }
    return 0;
}

static inline int si_put(int fd, const char *text) {
    return si_write(fd, text, si_length(text));
}

static inline int si_number(int fd, uint32_t value) {
    char digits[10];
    unsigned n = 0;
    do { digits[n++] = '0' + value % 10; value /= 10; } while (value);
    for (unsigned i = 0; i < n / 2; i++) {
        char c = digits[i]; digits[i] = digits[n - 1 - i]; digits[n - 1 - i] = c;
    }
    return si_write(fd, digits, n);
}

/* Require a complete file, reserving one byte for the string terminator. */
static inline int si_readfile(const char *path, char *buf, unsigned capacity) {
    if (!capacity) return -1;
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) return -1;
    unsigned done = 0;
    while (done + 1 < capacity) {
        int n = sys_read(fd, buf + done, capacity - 1 - done);
        if (n < 0 || (unsigned)n > capacity - 1 - done) {
            sys_close(fd); return -1;
        }
        if (!n) break;
        done += (unsigned)n;
    }
    char extra;
    int tail = sys_read(fd, &extra, 1);
    sys_close(fd);
    if (tail != 0) return -1;
    buf[done] = '\0';
    return (int)done;
}

static inline int si_copy(const char *path) {
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) {
        si_put(2, "cannot open "); si_put(2, path); si_put(2, "\n");
        return 1;
    }
    char buf[256];
    int n;
    while ((n = sys_read(fd, buf, sizeof(buf))) > 0) {
        if ((unsigned)n > sizeof(buf) || si_write(1, buf, (unsigned)n) < 0) {
            sys_close(fd); return 1;
        }
    }
    sys_close(fd);
    if (n < 0) { si_put(2, "cannot read "); si_put(2, path); si_put(2, "\n"); }
    return n < 0;
}

/* Read a decimal field at the start of a line; reject malformed overflow. */
static inline int si_field(const char *text, const char *key, uint32_t *value) {
    unsigned len = si_length(key);
    while (*text) {
        unsigned i = 0;
        while (i < len && text[i] == key[i]) i++;
        if (i == len) {
            const char *p = text + len;
            while (*p == ' ' || *p == '\t') p++;
            if (*p < '0' || *p > '9') return -1;
            uint32_t n = 0;
            do {
                unsigned digit = (unsigned)(*p++ - '0');
                if (n > (0xFFFFFFFFu - digit) / 10u) return -1;
                n = n * 10u + digit;
            } while (*p >= '0' && *p <= '9');
            if (*p && *p != '\n' && *p != ' ' && *p != '\t') return -1;
            *value = n;
            return 0;
        }
        while (*text && *text != '\n') text++;
        if (*text) text++;
    }
    return -1;
}

#endif

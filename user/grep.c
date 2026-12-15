#include "fileops.h"

/* Fixed strings, including across read boundaries and unterminated last lines. */
static char chunk[1024], line[65536];
static int ignore_case, invert, numbers, count_only, quiet, multiple;
static const char *needle;
static int needle_len;

static char fold(char c) {
    return ignore_case && c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c;
}

static int matches(int len) {
    for (int i = 0; i <= len - needle_len; i++) {
        int j = 0;
        while (j < needle_len && fold(line[i + j]) == fold(needle[j])) j++;
        if (j == needle_len) return !invert;
    }
    return invert;
}

static int scan(int fd, const char *name) {
    int length = 0, number = 0, count = 0;
    for (;;) {
        int n = read(fd, chunk, sizeof(chunk));
        if (n < 0) { complain("grep", name, "read failed"); return 2; }
        for (int i = 0; i < n || (!n && length); i++) {
            if (n && chunk[i] != '\n') {
                if (length == (int)sizeof(line)) { complain("grep", name, "line too long"); return 2; }
                line[length++] = chunk[i];
                continue;
            }
            number++;
            if (matches(length)) {
                count++;
                if (quiet) return 0;
                if (!count_only) {
                    if (multiple) printf("%s:", name);
                    if (numbers) printf("%d:", number);
                    if (write_all(1, line, length) || putchar('\n') == EOF) return 2;
                }
            }
            length = 0;
        }
        if (!n) break;
    }
    if (count_only && !quiet) {
        if (multiple) printf("%s:", name);
        printf("%d\n", count);
    }
    return !count;
}

int main(int argc, char **argv) {
    const char *help = "grep [-Finvcq] STRING [FILE...]";
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "--")) { i++; break; }
        for (char *p = argv[i] + 1; *p; p++) {
            if (*p == 'i') ignore_case = 1;
            else if (*p == 'n') numbers = 1;
            else if (*p == 'v') invert = 1;
            else if (*p == 'c') count_only = 1;
            else if (*p == 'q') quiet = 1;
            else if (*p != 'F') return usage(help);
        }
    }
    if (i == argc) return usage(help);
    needle = argv[i++];
    needle_len = strlen(needle);
    if (i == argc) return scan(0, "stdin");
    multiple = argc - i > 1;
    int status = 1;
    for (; i < argc; i++) {
        int fd = !strcmp(argv[i], "-") ? 0 : open(argv[i], O_RDONLY);
        if (fd < 0) { complain("grep", argv[i], "cannot open"); status = 2; continue; }
        int result = scan(fd, argv[i]);
        if (fd) close(fd);
        if (quiet && !result) return 0;
        if (result == 2 || (result == 0 && status != 2)) status = result;
    }
    return status;
}

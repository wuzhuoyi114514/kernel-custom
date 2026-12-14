/* Build with the host's Linux i386 libc, without any Antigravity headers. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

static __thread volatile int counter = 17;
static unsigned char bss[768 * 1024];

int main(int argc, char **argv) {
    if (argc != 2 || strcmp(argv[1], "check") || !getauxval(AT_PHDR) ||
        !getauxval(AT_PHNUM) || getauxval(AT_PAGESZ) != 4096 || !getauxval(AT_ENTRY) ||
        !getenv("PATH") || ++counter != 18) return 10;
    for (unsigned i = 0; i < sizeof(bss); i += 4096) {
        if (bss[i]) return 11;
        bss[i] = 1;
    }
    char *data = malloc(8192);
    if (!data) return 12;
    int fd = open("/proc/version", O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) return 13;
    int n = read(fd, data, 8191);
    if (n < 1 || close(fd)) return 14;
    data[n] = 0;
    void *p = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED || *(volatile int *)p) return 15;
    *(volatile int *)p = counter;
    if (munmap(p, 65536)) return 16;
    printf("Linux libc OK %s %s", argv[1], data);
    free(data);
    return 0;
}

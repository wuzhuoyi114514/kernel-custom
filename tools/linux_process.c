/* A Linux/glibc regression run inside AkaOS. No native ABI headers. */
#define _GNU_SOURCE
#include <errno.h>
#include <elf.h>
#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

static __thread volatile int tls = 23;
#define CHECK(expr) do { if (!(expr)) { \
    dprintf(2, "linux_process line %d errno %d\n", __LINE__, errno); return 1; \
} } while (0)

static int rejected_image(const void *image, int length) {
    int fd = open("/tmp/badelf", O_WRONLY | O_CREAT | O_TRUNC, 0755);
    CHECK(fd >= 0 && write(fd, image, length) == length);
    CHECK(close(fd) == 0);
    char *args[] = {"badelf", NULL};
    CHECK(execve("/tmp/badelf", args, NULL) == -1 && errno == ENOEXEC);
    return 0;
}

static int check_loader(void) {
    /* Start each case with the same valid, previously executed Linux ELF. */
    static union { Elf32_Ehdr eh; unsigned char bytes[16384]; } image;
    int fd = open("/usr/local/bin/lxstart", O_RDONLY);
    CHECK(fd >= 0);
    int n = read(fd, image.bytes, sizeof(image.bytes));
    CHECK(n > 0 && n < (int)sizeof(image.bytes) && !close(fd));
    Elf32_Ehdr original = image.eh;
    CHECK(rejected_image(&image, sizeof(image.eh)) == 0);
    image.eh.e_phoff = 0xfffffff0u;
    CHECK(rejected_image(&image, n) == 0);
    image.eh = original;
    image.eh.e_ident[EI_CLASS] = ELFCLASS64;
    CHECK(rejected_image(&image, n) == 0);
    image.eh = original;
    image.eh.e_machine = EM_ARM;
    CHECK(rejected_image(&image, n) == 0);
    image.eh = original;
    image.eh.e_entry = 0x08000000; /* outside the test program's executable segment */
    CHECK(rejected_image(&image, n) == 0);
    image.eh = original;
    Elf32_Phdr ph;
    memcpy(&ph, image.bytes + original.e_phoff, sizeof(ph));
    CHECK(ph.p_type == PT_LOAD && ph.p_filesz);
    ph.p_memsz = ph.p_filesz - 1;
    memcpy(image.bytes + original.e_phoff, &ph, sizeof(ph));
    CHECK(rejected_image(&image, n) == 0);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "child")) {
        CHECK(getenv("CHECK") && !strcmp(getenv("CHECK"), "passed"));
        CHECK(tls == 23 && getauxval(AT_BASE));
        CHECK(close(17) == -1 && errno == EBADF);
        return 37;
    }
    CHECK(argc == 1 && getauxval(AT_EXECFN) && getauxval(AT_RANDOM));
    CHECK(check_loader() == 0);
    CHECK(syscall(9999) == -1 && errno == ENOSYS);
    CHECK(syscall(SYS_write, 1, 1, 4) == -1 && errno == EFAULT);
    DIR *dir = opendir("/usr/local/bin");
    CHECK(dir);
    int found = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)))
        if (!strcmp(entry->d_name, "lxstart") && entry->d_type == DT_REG) found++;
    CHECK(closedir(dir) == 0 && found == 1);
    int fd = open("/tmp/linux-file", O_RDWR | O_CREAT | O_TRUNC, 0644);
    struct iovec vec[] = {{"ab", 2}, {"cdef", 4}};
    CHECK(fd >= 0 && writev(fd, vec, 2) == 6 && lseek(fd, -3, SEEK_END) == 3);
    char data[4] = {0};
    CHECK(read(fd, data, 3) == 3 && !strcmp(data, "def"));
    char *map = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    CHECK(map != MAP_FAILED && !memcmp(map, "abcdef", 6));
    map[0] = 'X';
    CHECK(mprotect(map, 4096, PROT_READ) == 0);
    CHECK(lseek(fd, 0, SEEK_SET) == 0);
    CHECK(read(fd, map, 1) == -1 && errno == EFAULT);
    CHECK(read(fd, data, 1) == 1 && data[0] == 'a');
    CHECK(close(fd) == 0 && munmap(map + 4096, 4096) == 0);
    CHECK(syscall(SYS_write, 1, map + 4095, 2) == -1 && errno == EFAULT);
    CHECK(syscall(SYS_execve, "/usr/bin/hello", map + 4095, NULL) == -1 && errno == EFAULT);
    CHECK(tls == 23 && map[0] == 'X');
    int p[2];
    CHECK(pipe(p) == 0);
    tls = 42;
    int pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        CHECK(tls == 42 && map[0] == 'X');
        tls = 8;
        CHECK(mprotect(map, 4096, PROT_READ | PROT_WRITE) == 0);
        map[0] = 'Y';
        CHECK(close(p[0]) == 0 && write(p[1], "ok", 2) == 2 && close(p[1]) == 0);
        int keep = open("/dev/null", O_RDONLY | O_CLOEXEC);
        CHECK(keep >= 0 && dup2(keep, 17) == 17);
        CHECK(fcntl(17, F_SETFD, FD_CLOEXEC) == 0);
        char *args[] = {"lxproc", "child", NULL};
        char *env[] = {"CHECK=passed", NULL};
        execve("/usr/local/bin/lxproc", args, env);
        return 2;
    }
    int status;
    CHECK(close(p[1]) == 0 && read(p[0], data, 2) == 2 && !memcmp(data, "ok", 2));
    CHECK(close(p[0]) == 0 && waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 37);
    CHECK(waitpid(pid, &status, 0) == -1 && errno == ECHILD);
    CHECK(tls == 42 && *map == 'X');
    pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        *(volatile char *)map = 'Z'; /* child's inherited page is still read-only */
        return 4;
    }
    CHECK(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
    CHECK(*map == 'X' && munmap(map, 4096) == 0);
    pid = fork();
    CHECK(pid >= 0);
    if (!pid) __builtin_trap();
    CHECK(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGILL);
    pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        char *args[] = {"hello", NULL};
        execve("/usr/bin/hello", args, NULL);
        return 3;
    }
    CHECK(sched_yield() == 0 && waitpid(pid, &status, 0) == pid && status == 0);
    puts("Linux process OK");
    return 0;
}

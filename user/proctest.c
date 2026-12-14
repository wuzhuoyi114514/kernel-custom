#include "sysinfo_lib.h"

static unsigned failures;
static char whole[2048], pieces[2048];

static void report(const char *label, int ok) {
    si_put(1, label);
    si_put(1, ok ? " PASS\n" : " FAIL\n");
    if (!ok) failures++;
}

static int read_chunks(int fd, char *out, unsigned cap, unsigned chunk) {
    unsigned used = 0;
    while (used + 1 < cap) {
        unsigned request = chunk;
        if (request > cap - used - 1) request = cap - used - 1;
        int n = sys_read(fd, out + used, request);
        if (n < 0 || (unsigned)n > request) return -1;
        if (!n) { out[used] = '\0'; return (int)used; }
        used += (unsigned)n;
    }
    return -1;
}

static int same_bytes(const char *a, const char *b, unsigned n) {
    for (unsigned i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static void test_reads(void) {
    int len = si_readfile("/proc/version", whole, sizeof(whole));
    report("version identifies Antigravity", len > 0 && si_find(whole, "Antigravity") != 0);
    int fd = sys_open("/proc/version", O_RDONLY);
    if (fd < 0) { report("open version", 0); return; }
    int n = read_chunks(fd, pieces, sizeof(pieces), 1);
    report("one-byte reads preserve content", len > 0 && n == len && same_bytes(whole, pieces, (unsigned)len));
    char guard[3] = { 'L', 'X', 'R' };
    report("EOF repeats without writing", sys_read(fd, guard + 1, 1) == 0 &&
           sys_read(fd, guard + 1, 1) == 0 && guard[0] == 'L' && guard[1] == 'X' && guard[2] == 'R');
    report("seek to start", sys_lseek(fd, 0, 0) == 0);
    n = read_chunks(fd, pieces, sizeof(pieces), 7);
    report("seven-byte reads preserve content", len > 0 && n == len && same_bytes(whole, pieces, (unsigned)len));

    sys_lseek(fd, 0, 0);
    int zero = sys_read(fd, guard + 1, 0);
    int first = sys_read(fd, guard + 1, 1);
    report("zero read and buffer bounds", zero == 0 && first == 1 && guard[1] == whole[0] &&
           guard[0] == 'L' && guard[2] == 'R' && sys_lseek(fd, 0, 1) == 1);
    /* UINT32_MAX is legal as the existing seek offset type. Even though the
     * signed return value is -1, it must never wrap a read back into the file. */
    sys_lseek(fd, 0xFFFFFFFFu, 0);
    report("large offset reads EOF", sys_read(fd, guard + 1, 1) == 0);
    sys_close(fd);

    fd = sys_open("/proc/version", O_RDONLY);
    int other = sys_open("/proc/version", O_RDONLY);
    char a = 0, b = 0;
    int independent = fd >= 0 && other >= 0 && sys_read(fd, &a, 1) == 1 &&
                      sys_read(fd, &a, 1) == 1 && sys_read(other, &b, 1) == 1 &&
                      a == whole[1] && b == whole[0];
    report("open descriptors have independent offsets", independent);
    if (fd >= 0) sys_close(fd);
    if (other >= 0) sys_close(other);
}

static void test_directory(void) {
    static const char *names[] = {"version", "uptime", "meminfo", "mounts", "tasks", "input", "net"};
    const unsigned files = sizeof(names) / sizeof(*names);
    struct stat st;
    int stat_ok = sys_stat("/proc", &st) == 0 && (st.st_mode & 0170000) == 0040000;
    report("proc directory stat", stat_ok);
    int fd = sys_open("/proc", O_RDONLY);
    if (fd < 0) { report("open proc directory", 0); return; }
    struct dirent entry;
    unsigned found = 0;
    int n, good = 1;
    unsigned entries = 0;
    while ((n = sys_getdents(fd, &entry, sizeof(entry))) > 0 && entries++ < 16) {
        unsigned index;
        for (index = 0; index < files; index++) if (si_equal(entry.d_name, names[index])) break;
        if (index == files || (found & (1u << index))) { good = 0; break; }
        found |= 1u << index;
    }
    report("directory lists each proc file once", good && n == 0 && found == (1u << files) - 1);
    report("directory EOF repeats", sys_getdents(fd, &entry, sizeof(entry)) == 0);
    report("directory seek restarts iteration", sys_lseek(fd, 0, 0) == 0 &&
           sys_getdents(fd, &entry, sizeof(entry)) > 0);
    sys_close(fd);
    report("proc file stat is read-only", sys_stat("/proc/version", &st) == 0 &&
           (st.st_mode & 0170000) == 0100000 && !(st.st_mode & 0222));
    report("unknown proc file absent", sys_stat("/proc/does-not-exist", &st) < 0);
}

static void test_readonly(void) {
    int fd = sys_open("/proc/version", O_WRONLY);
    int rejected = fd < 0 || sys_write(fd, "corrupt", 7) < 0;
    if (fd >= 0) sys_close(fd);
    report("proc rejects writes", rejected);
    fd = sys_open("/proc/version", O_WRONLY | O_TRUNC);
    report("proc rejects truncate", fd < 0);
    if (fd >= 0) sys_close(fd);
    fd = sys_open("/proc/new-file", O_CREAT | O_WRONLY);
    report("proc rejects create", fd < 0);
    if (fd >= 0) sys_close(fd);
    report("proc rejects mkdir", sys_mkdir("/proc/new-dir") < 0);
    int len = si_readfile("/proc/version", pieces, sizeof(pieces));
    report("failed writes leave version intact", len > 0 && si_equal(whole, pieces));
}

static void test_snapshots(void) {
    static const char *paths[] = { "/proc/meminfo", "/proc/input" };
    for (unsigned i = 0; i < 2; i++) {
        int fd = sys_open(paths[i], O_RDONLY);
        if (fd < 0) { report("open dynamic snapshot", 0); continue; }
        int n = read_chunks(fd, whole, sizeof(whole), 64);
        /* Keeping another open descriptor alive changes kernel heap usage.
         * The old meminfo descriptor must still show its captured values. */
        int extra = sys_open("/proc/version", O_RDONLY);
        sys_yield();
        int end = sys_lseek(fd, 0, 2);
        sys_lseek(fd, 0, 0);
        int tiny = read_chunks(fd, pieces, sizeof(pieces), 1);
        report(i == 0 ? "meminfo snapshot survives heap changes and byte reads" :
                        "input snapshot survives byte reads and seek",
               n > 0 && end == n && tiny == n && same_bytes(whole, pieces, (unsigned)n));
        if (extra >= 0) sys_close(extra);
        sys_close(fd);
    }
}

static void test_memory(void) {
    uint32_t total, free, used, limit, heap, heap_free;
    int n = si_readfile("/proc/meminfo", pieces, sizeof(pieces));
    int ok = n > 0 && si_field(pieces, "MemTotal:", &total) == 0 &&
             si_field(pieces, "MemFree:", &free) == 0 &&
             si_field(pieces, "MemUsed:", &used) == 0 &&
             si_field(pieces, "ManagedLimit:", &limit) == 0 &&
             free <= total && used == total - free && total <= limit && limit <= 131072;
    report("managed memory totals are consistent", ok);
    report("memory scope is explicit", n > 0 && si_find(pieces, "Scope:") != 0);
    report("heap totals are consistent", n > 0 && si_field(pieces, "HeapTotal:", &heap) == 0 &&
           si_field(pieces, "HeapFree:", &heap_free) == 0 && heap_free <= heap);
}

static const char *decimal(const char *p, uint32_t *out) {
    if (*p < '0' || *p > '9') return 0;
    uint32_t value = 0;
    while (*p >= '0' && *p <= '9') {
        unsigned digit = (unsigned)(*p++ - '0');
        if (value > (0xFFFFFFFFu - digit) / 10u) return 0;
        value = value * 10 + digit;
    }
    *out = value;
    return p;
}

static int uptime_value(uint32_t *seconds, uint32_t *hundredths) {
    char text[48];
    int n = si_readfile("/proc/uptime", text, sizeof(text));
    if (n <= 0) return 0;
    const char *p = decimal(text, seconds);
    if (!p || (unsigned)(p - text) + 4u != (unsigned)n || *p++ != '.' ||
        p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9' ||
        p[2] != '\n' || p[3] != '\0') return 0;
    *hundredths = (uint32_t)(p[0] - '0') * 10u + (uint32_t)(p[1] - '0');
    return 1;
}

static void test_uptime(void) {
    uint32_t seconds = 0, fraction = 0, later_seconds = 0, later_fraction = 0;
    int ok = uptime_value(&seconds, &fraction);
    sys_yield();
    ok = ok && uptime_value(&later_seconds, &later_fraction);
    report("uptime is valid and monotonic", ok && (later_seconds > seconds ||
           (later_seconds == seconds && later_fraction >= fraction)));
}

static int current_task_listed(void) {
    int n = si_readfile("/proc/tasks", pieces, sizeof(pieces));
    int own = 0;
    const char *p = pieces;
    while (n > 0 && *p && *p != '\n') p++;
    if (*p) p++;
    while (n > 0 && *p) {
        uint32_t pid, ppid;
        p = decimal(p, &pid);
        if (!p || *p++ != ' ') break;
        p = decimal(p, &ppid);
        if (!p || *p++ != ' ') break;
        if (pid == (uint32_t)sys_getpid() && ppid == (uint32_t)sys_getppid()) {
            const char *name = si_find(p, "proctest.elf");
            const char *running = si_find(p, "running");
            const char *end = p;
            while (*end && *end != '\n') end++;
            own = name && name < end && running && running < end;
        }
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return own;
}

static void test_tasks_mounts_input(void) {
    report("task list contains current pid and parent", current_task_listed());
    int n = si_readfile("/proc/mounts", pieces, sizeof(pieces));
    report("mount list contains proc and dev", n > 0 && si_find(pieces, "/proc") && si_find(pieces, "/dev"));
    n = si_readfile("/proc/input", pieces, sizeof(pieces));
    uint32_t keyboards, mice, ps2;
    int ok = n > 0 && si_field(pieces, "USBKeyboards:", &keyboards) == 0 && keyboards <= 32 &&
             si_field(pieces, "USBMice:", &mice) == 0 && mice <= 32 &&
             si_field(pieces, "PS2Initialized:", &ps2) == 0 && ps2 <= 1;
    report("input distinguishes native USB and PS2", ok && si_find(pieces, "USBController:") &&
           si_find(pieces, "PS2Scancodes:") && si_find(pieces, "CountScope:"));
}

static void test_fork(void) {
    char version[128];
    int n = si_readfile("/proc/version", version, sizeof(version));
    int fd = sys_open("/proc/version", O_RDONLY);
    char c;
    if (n < 3 || fd < 0 || sys_read(fd, &c, 1) != 1) {
        report("fork snapshot setup", 0);
        if (fd >= 0) sys_close(fd);
        return;
    }
    int child = sys_fork();
    if (child == 0) {
        int ok = sys_read(fd, &c, 1) == 1 && c == version[1] && current_task_listed();
        sys_close(fd);
        sys_exit(ok ? 0 : 1);
    }
    if (child < 0) { report("fork for task metadata", 0); sys_close(fd); return; }
    int status = -1;
    int waited = sys_waitpid(child, &status, 0);
    report("fork inherits task name and proc snapshot", waited == child && status == 0);
    report("fork shares offset and preserves parent snapshot", sys_read(fd, &c, 1) == 1 && c == version[2]);
    sys_close(fd);
}

void _start(void) {
    si_put(1, "=== proctest: live system files ===\n");
    test_reads();
    test_directory();
    test_readonly();
    test_snapshots();
    test_memory();
    test_uptime();
    test_tasks_mounts_input();
    test_fork();
    si_put(1, failures ? "=== PROCTEST: FAILURES ===\n" : "=== PROCTEST: ALL PASS ===\n");
    sys_exit(failures ? 1 : 0);
}

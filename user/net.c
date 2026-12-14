/* Small IPv4 diagnostics for the native shell. DNS and HTTP are user code. */
#include "sysinfo_lib.h"
#include <netinet/in.h>
#include <string.h>
#include <time.h>

static int error(const char *what, int code) {
    si_put(2, "net: "); si_put(2, what);
    if (code < 0) { si_put(2, " errno="); si_number(2, -code); }
    si_put(2, "\n");
    return 1;
}

static int decimal(const char **text, unsigned max) {
    const char *p = *text;
    if (*p < '0' || *p > '9') return -1;
    unsigned value = 0;
    do {
        value = value * 10 + *p++ - '0';
        if (value > max) return -1;
    } while (*p >= '0' && *p <= '9');
    *text = p;
    return value;
}

static uint32_t parse_ip(const char *p) {
    uint32_t ip = 0;
    for (unsigned i = 0; i < 4; i++) {
        int n = decimal(&p, 255);
        if (n < 0 || (i < 3 && *p++ != '.')) return 0;
        ip = ip * 256 + n;
    }
    return *p ? 0 : ip;
}

static void print_ip(uint32_t ip) {
    for (int i = 24; i >= 0; i -= 8) {
        si_number(1, (ip >> i) & 255);
        if (i) si_put(1, ".");
    }
}

static int open_peer(int protocol, uint32_t ip, unsigned port) {
    struct sockaddr_in addr = {AF_INET, htons(port), {htonl(ip)}, {0}};
    int fd = socket(AF_INET, protocol == IPPROTO_TCP ? SOCK_STREAM : SOCK_DGRAM, protocol);
    if (fd < 0) return fd;
    struct timeval tv = {5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0) { sys_close(fd); return rc; }
    return fd;
}

static uint32_t milliseconds(void) {
    struct timespec t = {0};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return 1000 * t.tv_sec + t.tv_nsec / 1000000;
}

static int ping(uint32_t ip) {
    int fd = open_peer(IPPROTO_ICMP, ip, 0);
    if (fd < 0) return error("ICMP", fd);
    unsigned char buf[32] = {8, 0, 0, 0, 0, 0, 0, 1};
    uint32_t start = milliseconds();
    int n = sys_write(fd, buf, sizeof(buf));
    if (n > 0) n = sys_read(fd, buf, sizeof(buf));
    sys_close(fd);
    if (n != sizeof(buf) || buf[0] || buf[7] != 1) return error("no echo reply", n);
    si_put(1, "Reply from "); print_ip(ip);
    si_put(1, " time="); si_number(1, milliseconds() - start); si_put(1, " ms\n");
    return 0;
}

static uint32_t dns_server(void) {
    char status[512];
    if (si_readfile("/proc/net", status, sizeof(status)) < 0) return 0;
    const char *p = si_find(status, "DNS: ");
    if (!p) return 0;
    char *end = strchr(p, '\n');
    if (!end) return 0;
    *end = 0;
    return parse_ip(p + 5);
}

static unsigned word(const uint8_t *p) { return (p[0] << 8) | p[1]; }

/* Expand one name into wire-label form for exact comparisons. Pointers
 * must go backwards and both expanded length and traversal are bounded. */
static int read_name(const uint8_t *p, unsigned n, unsigned pos, uint8_t *name) {
    unsigned end = 0, used = 0, jumps = 0;
    while (pos < n) {
        unsigned len = p[pos++];
        if ((len & 192) == 192) {
            if (pos == n || ++jumps > 16) return -1;
            unsigned target = (len & 63) * 256 + p[pos];
            if (target >= pos - 1) return -1;
            if (!end) end = pos + 1;
            pos = target;
            continue;
        }
        if (len > 63 || len > n - pos || used + len >= 255) return -1;
        name[used++] = len;
        if (!len) return end ? (int)end : (int)pos;
        while (len--) {
            unsigned c = p[pos++];
            if (!c) return -1;
            name[used++] = c >= 'A' && c <= 'Z' ? c + 32 : c;
        }
    }
    return -1;
}

static uint32_t resolve(const char *host, uint32_t server, unsigned port) {
    uint8_t p[512], want[256], owner[256];
    memset(p, 0, 12);
    if (!server || !*host || si_length(host) > 253) return 0;
    uint16_t id = milliseconds() + sys_getpid() * 17;
    p[0] = id >> 8; p[1] = id; p[2] = 1; p[5] = 1;
    unsigned n = 12;
    while (*host) {
        unsigned label = n++;
        while (*host && *host != '.') {
            if (n - label > 63 || *host <= ' ' || *host >= 127) return 0;
            p[n++] = *host++;
        }
        if (n == label + 1) return 0;
        p[label] = n - label - 1;
        if (*host) host++;
    }
    p[n++] = 0;
    if (read_name(p, n, 12, want) < 0) return 0;
    p[n++] = 0; p[n++] = 1; p[n++] = 0; p[n++] = 1;
    int fd = open_peer(IPPROTO_UDP, server, port);
    if (fd < 0) return 0;
    int size = sys_write(fd, p, n);
    if (size == (int)n) size = recv(fd, p, sizeof(p), MSG_TRUNC);
    sys_close(fd);
    if (size < 12 || size > (int)sizeof(p) || word(p) != id ||
        (word(p + 2) & 0xfa0f) != 0x8000 || word(p + 4) != 1) return 0;
    int at = read_name(p, size, 12, owner);
    if (at < 0 || at + 4 > size || strcmp((char *)owner, (char *)want) ||
        word(p + at) != 1 || word(p + at + 2) != 1) return 0;
    at += 4;
    for (unsigned i = 0; i < word(p + 6); i++) {
        at = read_name(p, size, at, owner);
        if (at < 0 || at + 10 > size) return 0;
        unsigned type = word(p + at), cls = word(p + at + 2), len = word(p + at + 8);
        at += 10;
        if (len > (unsigned)(size - at)) return 0;
        if (cls == 1 && !strcmp((char *)owner, (char *)want)) {
            if (type == 1 && len == 4) return ((uint32_t)word(p + at) << 16) | word(p + at + 2);
            if (type == 5 && read_name(p, size, at, want) != at + (int)len) return 0;
        }
        at += len;
    }
    return 0;
}

static int http(const char *host, uint32_t ip, unsigned port) {
    int fd = open_peer(IPPROTO_TCP, ip, port);
    if (fd < 0) return error("connect", fd);
    char buf[1024];
    strcpy(buf, "GET / HTTP/1.0\r\nHost: ");
    strncat(buf, host, 253);
    strncat(buf, "\r\nConnection: close\r\n\r\n", 40);
    int n = si_put(fd, buf);
    if (!n) {
        while ((n = sys_read(fd, buf, sizeof(buf))) > 0) {
            if (si_write(1, buf, n)) { n = -1; break; }
        }
    }
    sys_close(fd);
    return n < 0 ? error("HTTP I/O", n) : 0;
}

static int port_number(const char *s) {
    int port = decimal(&s, 65535);
    return *s ? -1 : port;
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    if (argc < 2) return si_copy("/proc/net");
    int lookup = si_equal(argv[1], "dns"), echo = si_equal(argv[1], "ping");
    if (argc < 3 || argc > (lookup ? 5 : echo ? 3 : 4) ||
        (!lookup && !echo && !si_equal(argv[1], "http")))
        return error("usage: net [ping HOST | dns NAME [SERVER [PORT]] | http HOST [PORT]]", 0);
    int port = lookup ? 53 : 80;
    if (argc > (lookup ? 4 : 3)) port = port_number(argv[argc - 1]);
    if (port <= 0) return error("invalid port", 0);
    uint32_t ip = lookup ? 0 : parse_ip(argv[2]);
    if (!ip) {
        uint32_t server = lookup && argc > 3 ? parse_ip(argv[3]) : dns_server();
        ip = resolve(argv[2], server, lookup ? port : 53);
        if (!ip) return error("DNS lookup failed", 0);
    }
    if (lookup) { print_ip(ip); si_put(1, "\n"); return 0; }
    return echo ? ping(ip) : http(argv[2], ip, port);
}

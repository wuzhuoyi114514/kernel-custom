/* Exercise real local streams, descriptor lifetime and the production
 * Wayland dispatcher in ring 3, before starting the graphical test. */
#include "wayland_server.h"
#include "sysinfo_lib.h"

static struct client server;
static struct stream peer;
#define CHECK(expr) do { if (!(expr)) { message("wltest failed " #expr "\n"); sys_exit(1); } } while (0)

static uint32_t free_kib(void) {
    char text[768];
    uint32_t value;
    CHECK(si_readfile("/proc/meminfo", text, sizeof(text)) > 0);
    CHECK(!si_field(text, "MemFree:", &value));
    return value;
}

static void exercise(void) {
    const struct sockaddr_un addr = {AF_UNIX, "/tmp/wltest"};
    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(listener >= 0 && fd >= 0);
    CHECK(!bind(listener, (const struct sockaddr *)&addr, sizeof(addr)));
    CHECK(bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0);
    CHECK(!listen(listener, 1) && accept(listener, NULL, NULL) == -EAGAIN);
    CHECK(!connect(fd, (const struct sockaddr *)&addr, sizeof(addr)));
    int file = sys_memfd_create(4097);
    CHECK(file >= 0 && sys_send_fd(fd, listener) < 0);
    CHECK(mmap(NULL, 4098, PROT_READ, MAP_SHARED, file, 0) == MAP_FAILED);
    volatile uint8_t *map = mmap(NULL, 4097, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
    CHECK(map != MAP_FAILED && map[4096] == 0);
    CHECK(!sys_send_fd(fd, file) && !sys_close(file));
    int other = accept(listener, NULL, NULL);
    CHECK(other >= 0 && !sys_close(listener));
    int received = sys_recv_fd(other);
    CHECK(received >= 0 && sys_recv_fd(other) == -EAGAIN);
    volatile uint8_t *alias = mmap(NULL, 1, PROT_READ, MAP_SHARED, received, 4096);
    CHECK(alias != MAP_FAILED && !sys_close(received));
    int pid = sys_fork();
    CHECK(pid >= 0);
    if (!pid) {
        map[4096] = 97;
        sys_exit(0);
    }
    int status = 1;
    CHECK(sys_waitpid(pid, &status, 0) == pid && !status && alias[0] == 97);
    CHECK(munmap((void *)(map + 1), 1) < 0);
    CHECK(!munmap((void *)map, 4097) && alias[0] == 97);
    CHECK(!munmap((void *)alias, 1) && munmap((void *)alias, 1) < 0);

    memset(&server, 0, sizeof(server));
    server.input.fd = other;
    peer = (struct stream){.fd = fd};
    /* Partial header, followed by the rest of the message and another request. */
    uint32_t req[] = {1, (12u << 16) | 1, 72, 1, 12u << 16, 40};
    CHECK(sys_write(fd, req, 5) == 5 && serve(&server) && !server.registry);
    CHECK(sys_write(fd, (char *)req+5, sizeof(req)-5) == (int)sizeof(req)-5);
    CHECK(serve(&server) && server.registry == 72);
    for (unsigned i = 0; i < GLOBAL_COUNT; i++) {
        int n = receive(&peer);
        CHECK(n >= 6 && peer.data[0] == 72 && peer.data[2] == i+1);
        CHECK(!strcmp(get_string(peer.data + 3, n - 4), globals[i]));
        consume(&peer, n);
    }
    CHECK(receive(&peer) == 3 && peer.data[0] == 40);
    consume(&peer, 3);
    CHECK(receive(&peer) == 3 && peer.data[0] == 1 && peer.data[2] == 40);
    consume(&peer, 3);
    CHECK(!new_id(&server, 72) && new_id(&server, 40));
    uint32_t bad[] = {0, 0, 55, 0, 2, 3, 0xfffffffc, XRGB8888};
    CHECK(!create_buffer(&server, bad));
    CHECK(SEND(fd, 1, 1, 72) && !serve(&server));
    CHECK(receive(&peer) > 4 && peer.data[0] == 1 && !(peer.data[1] & 0xffff));
    CHECK(!sys_close(other));
    CHECK(sys_read(fd, req, sizeof(req)) == 0 && sys_write(fd, req, 1) == -EPIPE);
    CHECK(!sys_close(fd));
    release_pool(&server);
}

void _start(void) {
#ifdef __x86_64__
    /* Fault in the static client buffers and code before taking the
     * baseline. The x86-64 loader demand-pages this executable. */
    exercise();
#endif
    uint32_t before = free_kib();
    for (int i = 0; i < 3; i++) {
        exercise();
        CHECK(free_kib() == before);
    }
    message("wltest passed\n");
    sys_exit(0);
}

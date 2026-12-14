/* Host model of the NIC boundary. Exercise production protocols without
 * a guest, wall-clock sleeps or any host network traffic. */
#include <assert.h>
#include <stdio.h>
#include "../net/core.h"
#include "e1000.h"

static bool link_up = true;
static uint8_t tx[1514], rx[1514];
static unsigned rx_size;
static const uint8_t router_mac[6] = {2, 0, 0, 0, 0, 1};
static const uint32_t router = 0xc0000201, host = 0xc0000207;

bool e1000_init(uint8_t mac[6]) {
    memcpy(mac, router_mac, 6);
    mac[5] = 7;
    return true;
}
bool e1000_link(void) { return link_up; }
bool e1000_send(const uint8_t *p, unsigned n) {
    assert(n >= 60 && n <= sizeof(tx));
    memcpy(tx, p, n);
    return true;
}
void e1000_poll(void (*input)(const uint8_t *, unsigned)) {
    if (rx_size) input(rx, rx_size);
    rx_size = 0;
}
static void advance(unsigned n) { while (n--) net_tick(); }

static void lease(void) {
    net_init(true);
    net_tick();
    assert(net.link && !net.ip && get16(tx + 12) == 0x0800);
    assert(get16(tx + 34) == 68 && get16(tx + 36) == 67);
    uint8_t p[300];
    memcpy(p, tx + 42, sizeof(p));
    assert(p[242] == 1);
    p[0] = 2;
    put32(p + 16, host);
    p[242] = 2;
    p[243] = 54; p[244] = 4; put32(p + 245, router);
    p[249] = 51; p[250] = 4; put32(p + 251, 8);
    p[255] = 1; p[256] = 4; put32(p + 257, 0xffffff00);
    p[261] = 3; p[262] = 4; put32(p + 263, router);
    p[267] = 255;
    dhcp_input(p, sizeof(p));
    net_tick();
    assert(tx[42 + 242] == 3 && !net.ip);
    p[242] = 5;
    for (unsigned n = 0; n < 268; n++) dhcp_input(p, n);
    assert(!net.ip);
    dhcp_input(p, sizeof(p));
    assert(net.ip == host && net.gateway == router);
    advance(400);
    assert(net.ip == host && get16(tx + 12) == 0x0806); /* unicast renewal needs ARP */
    advance(300);
    assert(net.ip == host && get32(tx + 30) == UINT32_MAX && tx[42 + 242] == 3);
    advance(100);
    assert(!net.ip && !net.gateway && tx[42 + 242] == 1);
    dhcp_input(p, sizeof(p)); /* previous transaction */
    assert(!net.ip);
    memcpy(p + 4, tx + 42 + 4, 4);
    p[242] = 2;
    dhcp_input(p, sizeof(p));
    net_tick();
    p[242] = 5;
    put32(p + 251, UINT32_MAX);
    dhcp_input(p, sizeof(p));
    assert(net.ip == host);
}

static void udp(void) {
    struct net_socket *s;
    assert(!net_open(SOCK_DGRAM, 0, &s));
    struct endpoint dest = {INADDR_LOOPBACK, 5000}, source;
    assert(!net_bind(s, dest));
    assert(net_send(s, NULL, 1473, &dest) == -EMSGSIZE);
    for (unsigned i = 0; i < 8; i++) assert(net_send(s, &i, 4, &dest) == 4);
    assert(net_send(s, NULL, 0, &dest) == -EAGAIN);
    unsigned before = net.drops;
    net_tick();
    assert(net.drops == before + 4);
    for (unsigned i = 0; i < 4; i++) {
        unsigned value;
        assert(net_recv(s, &value, 4, &source, 0) == 4 && value == i);
        assert(source.ip == dest.ip && source.port == dest.port);
    }
    assert(net_recv(s, NULL, 0, &source, 0) == -EAGAIN);
    net_close(s);
}

static void ethernet(void) {
    struct net_socket *s;
    struct endpoint dest = {0xc6336401, 80}; /* route through our gateway */
    assert(!net_open(SOCK_STREAM, 0, &s));
    assert(net_connect(s, dest) == -EINPROGRESS);
    assert(get16(tx + 12) == 0x0806 && get32(tx + 38) == router);
    memcpy(rx, net.mac, 6); memcpy(rx + 6, router_mac, 6);
    memcpy(rx + 12, tx + 12, 10);
    put16(rx + 20, 2);
    memcpy(rx + 22, router_mac, 6); put32(rx + 28, router);
    memcpy(rx + 32, net.mac, 6); put32(rx + 38, host);
    rx_size = 60;
    advance(10);
    assert(!memcmp(tx, router_mac, 6) && get16(tx + 12) == 0x0800);
    assert(get32(tx + 30) == dest.ip && tx[23] == IPPROTO_TCP && tx[47] == 2);
    uint32_t seq = get32(tx + 38);
    advance(200);
    assert(get32(tx + 38) == seq && net.retries >= 2);
    advance(2500);
    assert(net_connected(s) == -ETIMEDOUT);
    net_close(s);

    assert(!net_open(SOCK_DGRAM, 0, &s));
    assert(!net_connect(s, dest));
    assert(net_send(s, "hello", 5, NULL) == 5);
    assert(!checksum(tx + 14, 20, 0));
    assert(!transport_sum(host, dest.ip, IPPROTO_UDP, tx + 34, 13));
    struct endpoint local;
    assert(!net_name(s, false, &local));
    /* Reverse the IP addresses and ports. Both checksums stay valid. */
    memcpy(rx + 12, tx + 12, 48);
    put32(rx + 26, dest.ip); put32(rx + 30, host);
    put16(rx + 34, dest.port); put16(rx + 36, local.port);
    unsigned drops = net.drops;
    rx[42] ^= 1; rx_size = 60; net_tick();
    rx[42] ^= 1; rx_size = 45; net_tick();
    assert(net.drops == drops + 2);
    rx_size = 60; net_tick();
    char buf[5];
    struct endpoint peer;
    assert(net_recv(s, buf, 5, &peer, 0) == 5 && !memcmp(buf, "hello", 5));
    link_up = false;
    net_tick();
    assert(net_recv(s, buf, 5, &peer, 0) == -ENETDOWN);
    net_close(s);
}

int main(void) {
    lease();
    ethernet();
    udp();
    struct net_socket *fd[16], *extra;
    for (unsigned i = 0; i < 16; i++) assert(!net_open(SOCK_STREAM, 0, fd + i));
    assert(net_open(SOCK_DGRAM, 0, &extra) == -ENOBUFS);
    for (unsigned i = 0; i < 16; i++) net_close(fd[i]);
    puts("PASS: DHCP lease, ARP, route, retransmission, timeout, checksum, link loss and queue limits");
}

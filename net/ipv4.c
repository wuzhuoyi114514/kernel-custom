/* One Ethernet interface plus loopback. No frame buffer on the kernel stack.
 * TX copies into the device or loop ring before returning. RX borrows a frame
 * only until its callback returns. Neither path can re-enter the other. */
#include "core.h"
#include "e1000.h"

struct net_status net;
#ifdef AG_NATIVE64
const char *nic_name = "none";
static bool (*nic_send)(const uint8_t *, unsigned) = e1000_send;
static bool (*nic_link)(void) = e1000_link;
static void (*nic_poll)(void (*)(const uint8_t *, unsigned)) = e1000_poll;
#else
#define nic_send e1000_send
#define nic_link e1000_link
#define nic_poll e1000_poll
#endif
static uint32_t ticks;
static uint16_t ident;
static const uint8_t broadcast[6] = {255,255,255,255,255,255};
static uint8_t frame[1514];
static struct neighbor {
    uint32_t ip, deadline;
    uint8_t mac[6];
    bool valid;
    unsigned probes;
} neighbors[8];
static unsigned victim;
#define LOOP_SIZE 8
static struct { uint8_t data[1500]; unsigned size; } loop[LOOP_SIZE];
static unsigned first, count;

uint32_t net_ticks(void) { return ticks; }

uint16_t checksum(const uint8_t *p, unsigned len, uint32_t sum) {
    while (len >= 2) { sum += get16(p); len -= 2; p += 2; }
    if (len) sum += *p << 8;
    while (sum >> 16) sum = (sum & 65535) + (sum >> 16);
    return (uint16_t)~sum;
}

uint16_t transport_sum(uint32_t src, uint32_t dst, unsigned proto, const uint8_t *p, unsigned len) {
    uint32_t sum = (src >> 16) + (src & 65535) + (dst >> 16) + (dst & 65535);
    return checksum(p, len, sum + proto + len);
}

static int transmit(const uint8_t *mac, unsigned type, unsigned size) {
    memcpy(frame, mac, 6);
    memcpy(frame + 6, net.mac, 6);
    put16(frame + 12, type);
    if (size < 46) memset(frame + 14 + size, 0, 46 - size);
    if (!nic_send(frame, size < 46 ? 60 : size + 14)) return -EAGAIN;
    net.tx++;
    return 0;
}

static void arp_send(uint32_t dst, const uint8_t *target) {
    uint8_t *p = frame + 14;
    put16(p, 1); put16(p + 2, 0x0800);
    p[4] = 6; p[5] = 4;
    put16(p + 6, target ? 2 : 1);
    memcpy(p + 8, net.mac, 6);
    put32(p + 14, net.ip);
    if (target) memcpy(p + 18, target, 6);
    else memset(p + 18, 0, 6);
    put32(p + 24, dst);
    transmit(target ? target : broadcast, 0x0806, 28);
}

static struct neighbor *neighbor(uint32_t ip) {
    for (unsigned i = 0; i < 8; i++)
        if (neighbors[i].ip == ip) return &neighbors[i];
    struct neighbor *entry = &neighbors[victim++ % 8];
    *entry = (struct neighbor){ .ip = ip, .deadline = ticks };
    return entry;
}

static void arp_input(const uint8_t *p, unsigned len, const uint8_t *mac) {
    if (len < 28 || get32(p) != 0x00010800 || get16(p + 4) != 0x0604 ||
        !net.ip || get32(p + 24) != net.ip || memcmp(mac, p + 8, 6) || (mac[0] & 1)) return;
    uint32_t ip = get32(p + 14);
    unsigned op = get16(p + 6);
    if (!unicast(ip) || ip == net.ip || (op != 1 && op != 2)) return;
    if (op == 2 && memcmp(p + 18, net.mac, 6)) return;
    struct neighbor *entry = neighbor(ip);
    memcpy(entry->mac, mac, 6);
    entry->valid = true;
    entry->probes = 0;
    entry->deadline = ticks + 60 * TICKS_PER_SECOND;
    if (op == 1) arp_send(ip, mac);
}

static bool on_link(uint32_t ip) { return !((ip ^ net.ip) & net.mask); }

int ip_route(uint32_t dst, uint32_t *src) {
    if (dst == INADDR_LOOPBACK) { *src = dst; return 0; }
    if (!unicast(dst)) return -ENETUNREACH;
    if (!net.link || !net.ip) return -ENETDOWN;
    if ((!on_link(dst) && !net.gateway) || dst == (net.ip | ~net.mask)) return -ENETUNREACH;
    *src = net.ip;
    return 0;
}

int ip_send(uint32_t src, uint32_t dst, unsigned proto, const uint8_t *p, unsigned len) {
    if (len > IP_PAYLOAD) return -EMSGSIZE;
    bool local = dst == INADDR_LOOPBACK || (net.ip && dst == net.ip);
    const uint8_t *mac = broadcast;
    if (!local && dst != UINT32_MAX) {
        if (!net.link || !net.ip || net.ip != src) return -ENETDOWN;
        uint32_t hop = on_link(dst) ? dst : net.gateway;
        if (!hop) return -ENETUNREACH;
        struct neighbor *entry = neighbor(hop);
        if (due(entry->deadline)) {
            entry->valid = false;
            entry->deadline = ticks + TICKS_PER_SECOND;
            if (entry->probes == 3) {
                entry->probes = 0;
                return -EHOSTUNREACH;
            }
            entry->probes++;
            arp_send(hop, NULL);
        }
        if (!entry->valid) return -EAGAIN;
        mac = entry->mac;
    }
    uint8_t *ip = frame + 14;
    put16(ip, 0x4500); put16(ip + 2, 20 + len);
    put16(ip + 4, ++ident); put16(ip + 6, 0x4000);
    ip[8] = 64; ip[9] = proto;
    put16(ip + 10, 0);
    put32(ip + 12, src); put32(ip + 16, dst);
    put16(ip + 10, checksum(ip, 20, 0));
    memcpy(ip + 20, p, len);
    if (!local) return transmit(mac, 0x0800, 20 + len);
    if (count == LOOP_SIZE) return -EAGAIN;
    unsigned slot = (first + count++) % LOOP_SIZE;
    loop[slot].size = len + 20;
    memcpy(loop[slot].data, ip, len + 20);
    return 0;
}

int udp_send(struct endpoint src, struct endpoint dst, const void *data, unsigned len) {
    static uint8_t p[IP_PAYLOAD];
    if (len > sizeof(p) - 8) return -EMSGSIZE;
    put16(p, src.port); put16(p + 2, dst.port);
    put16(p + 4, len + 8); put16(p + 6, 0);
    if (len) memcpy(p + 8, data, len);
    uint16_t sum = transport_sum(src.ip, dst.ip, IPPROTO_UDP, p, len + 8);
    put16(p + 6, sum ? sum : 0xffff);
    return ip_send(src.ip, dst.ip, IPPROTO_UDP, p, len + 8);
}

static void ip_input(const uint8_t *ip, unsigned size, bool local) {
    if (size < 20 || (ip[0] >> 4) != 4 || !ip[8] || (get16(ip + 6) & 0xbfff)) goto drop;
    unsigned hlen = (ip[0] & 15) * 4, total = get16(ip + 2);
    if (hlen < 20 || total < hlen || total > size || total > 1500 || checksum(ip, hlen, 0)) goto drop;
    uint32_t src = get32(ip + 12), dst = get32(ip + 16);
    if (!local && (!unicast(src) || src == net.ip)) goto drop;
    bool ours = (net.ip && dst == net.ip) || (local && dst == INADDR_LOOPBACK);
    unsigned len = total - hlen, proto = ip[9];
    const uint8_t *p = ip + hlen;
    if (proto == IPPROTO_UDP) {
        if (len < 8 || get16(p + 4) != len ||
            (get16(p + 6) && transport_sum(src, dst, proto, p, len))) goto drop;
        unsigned sport = get16(p), dport = get16(p + 2);
        if (!local && dport == 68 && sport == 67) dhcp_input(p + 8, len - 8);
        else if (ours) datagram_input(proto, (struct endpoint){src, sport},
                                      (struct endpoint){dst, dport}, p + 8, len - 8);
    } else if (ours && proto == IPPROTO_ICMP) {
        if (len < 8 || p[1] || checksum(p, len, 0)) goto drop;
        if (p[0] == 8) {
            static uint8_t reply[IP_PAYLOAD];
            memcpy(reply, p, len);
            reply[0] = 0;
            put16(reply + 2, 0);
            put16(reply + 2, checksum(reply, len, 0));
            ip_send(dst, src, proto, reply, len);
        } else if (!p[0]) {
            datagram_input(proto, (struct endpoint){src, 0},
                           (struct endpoint){dst, get16(p + 4)}, p, len);
        }
    } else if (ours && proto == IPPROTO_TCP) {
        if (len < 20 || (p[12] >> 4) < 5 || (p[12] >> 4) * 4u > len ||
            transport_sum(src, dst, proto, p, len)) goto drop;
        tcp_input(src, dst, p, len);
    }
    return;
drop:
    net.drops++;
}

static void receive(const uint8_t *p, unsigned len) {
    if (len < 14 || (memcmp(p, net.mac, 6) && memcmp(p, broadcast, 6))) return;
    net.rx++;
    unsigned type = get16(p + 12);
    if (type == 0x0806) arp_input(p + 14, len - 14, p + 6);
    if (type == 0x0800) ip_input(p + 14, len - 14, false);
}

void ip_configure(uint32_t ip, uint32_t mask, uint32_t gateway, uint32_t dns) {
    if (net.ip && net.ip != ip) sockets_address_lost(net.ip);
    if (net.ip != ip || net.mask != mask || net.gateway != gateway)
        memset(neighbors, 0, sizeof(neighbors));
    net.ip = ip; net.mask = mask; net.gateway = gateway; net.dns = dns;
}

void net_init(bool dhcp) {
    net.enabled = dhcp;
    net.present = dhcp && e1000_init(net.mac);
#ifdef AG_NATIVE64
    if (net.present) nic_name = "e1000";
    else if (dhcp && rtl8139_init(net.mac)) {
        nic_name = "rtl8139";
        nic_send = rtl8139_send;
        nic_link = rtl8139_link;
        nic_poll = rtl8139_poll;
        net.present = true;
    }
#endif
}

void net_tick(void) {
    ticks++;
    if (net.present) {
        bool up = nic_link();
        if (up != net.link) {
            net.link = up;
            if (up) dhcp_start();
            else ip_configure(0, 0, 0, 0);
        }
        if (up) {
            nic_poll(receive);
            dhcp_tick();
        }
    }
    for (unsigned budget = LOOP_SIZE; count && budget; budget--) {
        ip_input(loop[first].data, loop[first].size, true);
        first = (first + 1) % LOOP_SIZE;
        count--;
    }
    tcp_tick();
}

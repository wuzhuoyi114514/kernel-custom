/* BOOTP/DHCPv4 client. All retries are driven by PIT ticks. The address
 * stays usable during renewal and is withdrawn on NAK, link loss or expiry. */
#include "core.h"

enum phase { SELECTING, REQUESTING, BOUND, RENEWING, REBINDING };
static struct {
    enum phase phase;
    uint32_t xid, offer, server, retry, renew, rebind, expiry;
    unsigned attempts;
    bool permanent;
} client;

void dhcp_start(void) {
    ip_configure(0, 0, 0, 0);
    client.phase = SELECTING;
    client.xid += 0x41ab5001u + get32(net.mac + 2) + net_ticks();
    client.retry = net_ticks();
    client.attempts = 0;
}

static void request(void) {
    static uint8_t p[300];
    memset(p, 0, sizeof(p));
    p[0] = 1; p[1] = 1; p[2] = 6;
    put32(p + 4, client.xid);
    if (net.ip) put32(p + 12, net.ip);
    else put16(p + 10, 0x8000);
    memcpy(p + 28, net.mac, 6);
    put32(p + 236, 0x63825363);
    uint8_t *opt = p + 240;
    *opt++ = 53; *opt++ = 1; *opt++ = client.phase == SELECTING ? 1 : 3;
    if (client.phase == REQUESTING) {
        *opt++ = 50; *opt++ = 4; put32(opt, client.offer); opt += 4;
        *opt++ = 54; *opt++ = 4; put32(opt, client.server); opt += 4;
    }
    *opt++ = 55; *opt++ = 4;
    *opt++ = 1; *opt++ = 3; *opt++ = 6; *opt++ = 51;
    *opt = 255;
    uint32_t dst = client.phase == RENEWING ? client.server : UINT32_MAX;
    udp_send((struct endpoint){net.ip, 68}, (struct endpoint){dst, 67}, p, sizeof(p));
}

void dhcp_tick(void) {
    if (net.ip) {
        if (client.permanent) return;
        if (due(client.expiry)) dhcp_start();
        else if (client.phase == BOUND && due(client.renew)) {
            client.phase = RENEWING;
            client.xid++;
            client.attempts = 0;
            client.retry = net_ticks();
        } else if (client.phase == RENEWING && due(client.rebind)) {
            client.phase = REBINDING;
            client.retry = net_ticks();
        }
    }
    if (client.phase == BOUND || !due(client.retry)) return;
    if (client.phase == REQUESTING && client.attempts >= 4) dhcp_start();
    request();
    client.retry = net_ticks() + (TICKS_PER_SECOND << client.attempts);
    if (client.attempts < 4) client.attempts++;
}

void dhcp_input(const uint8_t *p, unsigned len) {
    if (len < 241 || p[0] != 2 || p[1] != 1 || p[2] != 6 || get32(p + 4) != client.xid ||
        memcmp(p + 28, net.mac, 6) || get32(p + 236) != 0x63825363 || client.phase == BOUND) return;
    uint32_t ip = get32(p + 16), server = 0, mask = net.mask, gw = net.gateway, dns = net.dns;
    uint32_t lease = 0, type = 0;
    unsigned i = 240;
    while (i < len && p[i] != 255) {
        unsigned key = p[i++];
        if (!key) continue;
        if (i == len) return;
        unsigned n = p[i++];
        if (n > len - i) return;
        if (key == 53 && n == 1) type = p[i];
        if (key == 54 && n == 4) server = get32(p + i);
        if (key == 51 && n == 4) lease = get32(p + i);
        if (key == 1 && n == 4) mask = get32(p + i);
        if (key == 3 && n >= 4) gw = get32(p + i);
        if (key == 6 && n >= 4) dns = get32(p + i);
        i += n;
    }
    if (i == len || !unicast(server)) return;
    if (client.phase == SELECTING) {
        if (type != 2 || !unicast(ip)) return;
        client.phase = REQUESTING;
        client.offer = ip;
        client.server = server;
        client.attempts = 0;
        client.retry = net_ticks();
        return;
    }
    if (client.phase != REBINDING && server != client.server) return;
    if (type == 6) { dhcp_start(); client.retry += TICKS_PER_SECOND; return; }
    if (type != 5 || !lease || !mask || (~mask & (~mask + 1u)) ||
        ip != client.offer || !unicast(ip) || ip == (ip | ~mask)) return;
    if (!unicast(gw) || ((gw ^ ip) & mask)) gw = 0;
    ip_configure(ip, mask, gw, unicast(dns) ? dns : 0);
    client.phase = BOUND;
    client.server = server;
    client.permanent = lease == UINT32_MAX;
    /* Keep all wrap-safe deadlines within the signed half of the tick range. */
    if (lease > INT32_MAX / TICKS_PER_SECOND) lease = INT32_MAX / TICKS_PER_SECOND;
    uint32_t duration = lease * TICKS_PER_SECOND;
    client.renew = net_ticks() + duration / 2;
    client.rebind = net_ticks() + duration - duration / 8;
    client.expiry = net_ticks() + duration;
}

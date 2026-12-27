#include "socket.h"

struct net_socket sockets[SOCKETS];
static uint16_t ephemeral = 49152;

int net_open(int type, int protocol, struct net_socket **out) {
    if (!protocol) protocol = type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP;
    if (!((type == SOCK_STREAM && protocol == IPPROTO_TCP) ||
          (type == SOCK_DGRAM && (protocol == IPPROTO_UDP || protocol == IPPROTO_ICMP))))
        return -EPROTONOSUPPORT;
    for (unsigned i = 0; i < SOCKETS; i++) {
        if (sockets[i].proto) continue;
        *out = &sockets[i];
        memset(*out, 0, sizeof(**out));
        (*out)->proto = protocol;
        return 0;
    }
    return -ENOBUFS;
}

void net_close(struct net_socket *s) {
    if (s->proto == IPPROTO_TCP) tcp_close(s);
    else s->proto = 0;
}

/* Link loss wakes waiters on the old address. Wildcard listeners and
 * loopback remain usable. A pending child has no file to own its slot. */
void sockets_address_lost(uint32_t ip) {
    for (unsigned i = 0; i < SOCKETS; i++) {
        struct net_socket *s = &sockets[i];
        if (!s->proto || s->local.ip != ip) continue;
        if (s->proto == IPPROTO_TCP) {
            if (s->tcp.listener || s->tcp.detached) { s->proto = 0; continue; }
            s->tcp.flags = 0;
            s->state = FAILED;
        }
        s->error = ENETDOWN;
    }
}

void net_set_reuse(struct net_socket *s, bool reuse) { s->reuse = reuse; }
bool net_reuse(const struct net_socket *s) { return s->reuse; }

static bool in_use(unsigned proto, struct endpoint addr, bool reuse) {
    for (unsigned i = 0; i < SOCKETS; i++) {
        struct net_socket *s = &sockets[i];
        if (reuse && s->proto == IPPROTO_TCP && s->tcp.detached && s->reuse) continue;
        if (s->proto == proto && s->local.port == addr.port &&
            (!s->local.ip || !addr.ip || s->local.ip == addr.ip)) return true;
    }
    return proto == IPPROTO_UDP && addr.port == 68;
}

int net_bind(struct net_socket *s, struct endpoint local) {
    if (s->local.port || s->state != IDLE) return -EINVAL;
    if (local.ip && local.ip != INADDR_LOOPBACK && local.ip != net.ip) return -EADDRNOTAVAIL;
    if (!local.port) {
        do {
            local.port = ephemeral++;
            if (!ephemeral) ephemeral = 49152;
        } while (in_use(s->proto, local, false)); /* At most SOCKETS ports occupied. */
    } else if (in_use(s->proto, local, s->reuse)) return -EADDRINUSE;
    s->local = local;
    return 0;
}

static int source_for(struct net_socket *s, struct endpoint dst, struct endpoint *src) {
    if (!dst.port && s->proto != IPPROTO_ICMP) return -EINVAL;
    uint32_t ip;
    int err = ip_route(dst.ip, &ip);
    if (err) return err;
    if (s->local.ip && s->local.ip != ip) return -EADDRNOTAVAIL;
    if (!s->local.port && (err = net_bind(s, (struct endpoint){0}))) return err;
    *src = (struct endpoint){ip, s->local.port};
    return 0;
}

int net_connect(struct net_socket *s, struct endpoint remote) {
    if (s->state == SYN_SENT) return -EALREADY;
    if (s->state != IDLE && s->proto == IPPROTO_TCP) return -EISCONN;
    struct endpoint local;
    int err = source_for(s, remote, &local);
    if (err) return err;
    s->local = local;
    if (s->proto == IPPROTO_ICMP) remote.port = 0;
    s->peer = remote;
    if (s->proto == IPPROTO_TCP) return tcp_connect(s);
    s->state = ESTABLISHED;
    return 0;
}

int net_name(struct net_socket *s, bool peer, struct endpoint *out) {
    if (peer && s->state != ESTABLISHED) return -ENOTCONN;
    *out = peer ? s->peer : s->local;
    return 0;
}

int net_error(struct net_socket *s) {
    int error = s->error;
    s->error = 0;
    return error;
}

int net_type(const struct net_socket *s) {
    return s->proto == IPPROTO_TCP ? SOCK_STREAM : SOCK_DGRAM;
}

/* Linux poll bits. A connecting socket becomes writable only after the
 * handshake, and a listener is readable only for completed connections. */
unsigned net_ready(const struct net_socket *s) {
    enum { IN = 1, OUT = 4, ERR = 8, HUP = 16 };
    unsigned mask = s->error ? ERR : 0;
    if (s->proto != IPPROTO_TCP) return mask | OUT | (s->queued ? IN : 0);
    if (s->state == LISTENING) {
        for (unsigned i = 0; i < SOCKETS; i++) {
            const struct net_socket *child = &sockets[i];
            if (child->proto == IPPROTO_TCP && child->tcp.listener == s && child->state == ESTABLISHED)
                return mask | IN;
        }
        return mask;
    }
    if (s->state == FAILED || s->state == IDLE) return mask | OUT | HUP;
    if (s->state != ESTABLISHED) return mask;
    if (s->queued || s->tcp.eof || s->tcp.shut_read) mask |= IN;
    if (s->tcp.shut_write || (!s->tcp.flags && s->tcp.window)) mask |= OUT;
    if ((s->tcp.eof || s->tcp.shut_read) && s->tcp.shut_write) mask |= HUP;
    return mask;
}

void datagram_input(unsigned proto, struct endpoint src, struct endpoint dst,
                    const uint8_t *data, unsigned len) {
    if (!dst.port) return;
    for (unsigned i = 0; i < SOCKETS; i++) {
        struct net_socket *s = &sockets[i];
        if (s->proto != proto || s->local.port != dst.port ||
            (s->local.ip && s->local.ip != dst.ip) ||
            (s->peer.ip && (s->peer.ip != src.ip || s->peer.port != src.port))) continue;
        if (s->queued == QUEUE) { net.drops++; return; }
        struct datagram *d = &s->udp.packets[(s->udp.first + s->queued++) % QUEUE];
        d->source = src;
        d->length = len;
        memcpy(d->data, data, len);
        return;
    }
}

int net_send(struct net_socket *s, const void *data, unsigned len, const struct endpoint *to) {
    if (s->proto == IPPROTO_TCP) return tcp_send(s, data, len);
    if (s->error) return -net_error(s);
    if (!to && !s->peer.ip) return -EDESTADDRREQ;
    struct endpoint dest = to ? *to : s->peer, src;
    int err = source_for(s, dest, &src);
    if (err) return err;
    if (s->proto == IPPROTO_ICMP) {
        static uint8_t echo[IP_PAYLOAD];
        if (len > sizeof(echo)) return -EMSGSIZE;
        if (len < 8 || get16(data) != 0x0800) return -EINVAL;
        memcpy(echo, data, len);
        put16(echo + 4, src.port);
        put16(echo + 2, 0);
        put16(echo + 2, checksum(echo, len, 0));
        err = ip_send(src.ip, dest.ip, IPPROTO_ICMP, echo, len);
    } else err = udp_send(src, dest, data, len);
    return err ? err : (int)len;
}

int net_recv(struct net_socket *s, void *data, unsigned len, struct endpoint *from, int flags) {
    if (s->proto == IPPROTO_TCP) {
        *from = s->peer;
        return tcp_recv(s, data, len, flags);
    }
    if (s->error) return -net_error(s);
    if (!s->queued) return -EAGAIN;
    struct datagram *d = &s->udp.packets[s->udp.first];
    *from = d->source;
    if (len > d->length) len = d->length;
    if (len) memcpy(data, d->data, len);
    if (!(flags & MSG_PEEK)) {
        s->udp.first = (s->udp.first + 1) % QUEUE;
        s->queued--;
    }
    return (flags & MSG_TRUNC) ? d->length : len;
}

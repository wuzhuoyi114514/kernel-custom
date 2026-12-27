/* Minimal, in-order TCP. One unacknowledged segment per connection limits
 * memory and avoids a transmit queue. seq..next spans the outstanding bytes,
 * including SYN/FIN. A gap in the input stream elicits a duplicate ACK. */
#include "socket.h"

enum { FIN = 1, SYN = 2, RST = 4, PSH = 8, ACK = 16 };
static uint32_t isn;

static int segment(struct endpoint src, struct endpoint dst, uint32_t seq, uint32_t ack,
                   unsigned flags, unsigned window, const uint8_t *data, unsigned len) {
    static uint8_t p[IP_PAYLOAD];
    unsigned hlen = flags & SYN ? 24 : 20;
    put16(p, src.port); put16(p + 2, dst.port);
    put32(p + 4, seq); put32(p + 8, ack);
    p[12] = hlen << 2; p[13] = flags;
    put16(p + 14, window); put32(p + 16, 0);
    if (flags & SYN) { put16(p + 20, 0x0204); put16(p + 22, TCP_MSS); }
    if (len) memcpy(p + hlen, data, len);
    put16(p + 16, transport_sum(src.ip, dst.ip, IPPROTO_TCP, p, hlen + len));
    return ip_send(src.ip, dst.ip, IPPROTO_TCP, p, hlen + len);
}

static void acknowledge(struct net_socket *s) {
    segment(s->local, s->peer, s->tcp.next, s->tcp.expected, ACK,
            sizeof(s->tcp.rx) - s->queued, NULL, 0);
}

static void transmit(struct net_socket *s) {
    int err = segment(s->local, s->peer, s->tcp.seq, s->tcp.expected, s->tcp.flags,
                      sizeof(s->tcp.rx) - s->queued, s->tcp.tx, s->tcp.length);
    if (s->tcp.attempts++) net.retries++;
    /* A pending ARP lookup is serviced by the next PIT ticks. */
    unsigned delay = err && s->tcp.attempts == 1 ? 10 :
                     (TICKS_PER_SECOND << (s->tcp.attempts > 2 ? 2 : s->tcp.attempts - 1));
    s->tcp.retry = net_ticks() + delay;
}

static void start_segment(struct net_socket *s, unsigned flags, unsigned length) {
    s->tcp.flags = flags;
    s->tcp.length = length;
    s->tcp.next = s->tcp.seq + length + !!(flags & (SYN | FIN));
    s->tcp.attempts = 0;
    transmit(s);
}

static void fail(struct net_socket *s, int error) {
    if (s->tcp.listener || s->tcp.detached) { s->proto = 0; return; }
    s->state = FAILED;
    s->error = error;
    s->tcp.flags = 0;
}

static unsigned peer_mss(const uint8_t *p, unsigned hlen) {
    for (unsigned i = 20; i < hlen;) {
        unsigned kind = p[i++];
        if (!kind) break;
        if (kind == 1) continue;
        if (i == hlen || p[i] < 2 || p[i] > hlen - i + 1) break;
        if (kind == 2 && p[i] == 4) {
            unsigned mss = get16(p + i + 1);
            if (mss) return mss < TCP_MSS ? mss : TCP_MSS;
        }
        i += p[i] - 1;
    }
    return 536;
}

static uint32_t initial_seq(void) {
    isn += 64001;
    return isn + 2500u * net_ticks();
}

int tcp_connect(struct net_socket *s) {
    s->state = SYN_SENT;
    s->tcp.seq = initial_seq();
    start_segment(s, SYN, 0);
    return -EINPROGRESS;
}

int net_connected(struct net_socket *s) {
    if (s->state == ESTABLISHED) return 0;
    if (s->state == FAILED) return s->error ? -net_error(s) : -ENOTCONN;
    return -EINPROGRESS;
}

int net_listen(struct net_socket *s, int backlog) {
    if (s->proto != IPPROTO_TCP) return -EOPNOTSUPP;
    if (s->state != IDLE && s->state != LISTENING) return -EINVAL;
    if (!s->local.port) {
        int err = net_bind(s, (struct endpoint){0});
        if (err) return err;
    }
    s->state = LISTENING;
    s->tcp.backlog = backlog < 1 ? 1 : backlog > 8 ? 8 : backlog;
    return 0;
}

int net_accept(struct net_socket *s, struct net_socket **out) {
    if (s->error) return -net_error(s);
    if (s->state != LISTENING) return -EINVAL;
    for (unsigned i = 0; i < SOCKETS; i++) {
        struct net_socket *child = &sockets[i];
        if (child->proto == IPPROTO_TCP && child->tcp.listener == s && child->state == ESTABLISHED) {
            child->tcp.listener = NULL;
            *out = child;
            return 0;
        }
    }
    return -EAGAIN;
}

static void passive_open(struct net_socket *listener, struct endpoint local, struct endpoint peer,
                         const uint8_t *p, unsigned hlen) {
    unsigned count = 0;
    for (unsigned i = 0; i < SOCKETS; i++)
        if (sockets[i].proto == IPPROTO_TCP && sockets[i].tcp.listener == listener) count++;
    struct net_socket *child;
    if (count >= listener->tcp.backlog || net_open(SOCK_STREAM, IPPROTO_TCP, &child)) return;
    child->local = local;
    child->reuse = listener->reuse;
    child->peer = peer;
    child->state = SYN_RECEIVED;
    child->tcp.listener = listener;
    child->tcp.seq = initial_seq();
    child->tcp.expected = get32(p + 4) + 1;
    child->tcp.mss = peer_mss(p, hlen);
    start_segment(child, SYN | ACK, 0);
}

static void finish_write(struct net_socket *s) {
    if (s->tcp.shut_write && !s->tcp.fin_sent && !s->tcp.flags) {
        s->tcp.fin_sent = true;
        start_segment(s, FIN | ACK, 0);
    }
}

void tcp_input(uint32_t src, uint32_t dst, const uint8_t *p, unsigned len) {
    struct endpoint peer = {src, get16(p)}, local = {dst, get16(p + 2)};
    unsigned flags = p[13], hlen = (p[12] >> 4) * 4;
    uint32_t seq = get32(p + 4), ack = get32(p + 8);
    len -= hlen;
    if (!peer.port || !local.port) return;
    struct net_socket *s = NULL, *listener = NULL;
    for (unsigned i = 0; i < SOCKETS; i++) {
        struct net_socket *t = &sockets[i];
        if (t->proto != IPPROTO_TCP || t->local.port != local.port ||
            (t->local.ip && t->local.ip != dst) || t->state == FAILED) continue;
        if (t->state == LISTENING) listener = t;
        else if (t->peer.ip == src && t->peer.port == peer.port) { s = t; break; }
    }
    if (!s) {
        if (flags & RST) return;
        if (listener && (flags & (SYN | ACK | FIN)) == SYN) {
            passive_open(listener, local, peer, p, hlen);
        } else if (flags & ACK) {
            segment(local, peer, ack, 0, RST, 0, NULL, 0);
        } else {
            segment(local, peer, 0, seq + len + !!(flags & SYN) + !!(flags & FIN),
                    RST | ACK, 0, NULL, 0);
        }
        return;
    }
    if (s->state == SYN_SENT) {
        if (!(flags & ACK) || ack != s->tcp.next) return;
        if (flags & RST) { fail(s, ECONNREFUSED); return; }
        if (!(flags & SYN) || flags & FIN) return;
        s->tcp.expected = seq + 1;
        s->tcp.mss = peer_mss(p, hlen);
        s->tcp.seq = ack;
        s->tcp.flags = 0;
        s->tcp.window = get16(p + 14);
        s->state = ESTABLISHED;
        acknowledge(s);
        return;
    }
    if (flags & RST) {
        if (seq == s->tcp.expected) fail(s, ECONNRESET);
        return;
    }
    if (s->state == SYN_RECEIVED) {
        if ((flags & (SYN | ACK)) != ACK || ack != s->tcp.next || seq != s->tcp.expected) return;
        s->state = ESTABLISHED;
    }
    if (seq != s->tcp.expected || (flags & SYN)) { acknowledge(s); return; }
    if (!(flags & ACK) || (int32_t)(ack - s->tcp.next) > 0) return;
    if ((int32_t)(ack - s->tcp.seq) >= 0) {
        s->tcp.window = get16(p + 14);
        if (ack == s->tcp.next) {
            s->tcp.flags = 0;
            s->tcp.seq = ack;
        } else if (ack != s->tcp.seq) {
            unsigned n = ack - s->tcp.seq;
            s->tcp.length -= n;
            memmove(s->tcp.tx, s->tcp.tx + n, s->tcp.length);
            s->tcp.seq = ack;
        }
    }
    if (len || (flags & FIN)) {
        if (!s->tcp.eof && len <= sizeof(s->tcp.rx) - s->queued) {
            if (!s->tcp.shut_read) {
                memcpy(s->tcp.rx + s->queued, p + hlen, len);
                s->queued += len;
            }
            s->tcp.expected += len;
            if (flags & FIN) { s->tcp.eof = true; s->tcp.expected++; }
        }
        acknowledge(s);
    }
    finish_write(s);
}

int tcp_send(struct net_socket *s, const void *data, unsigned len) {
    if (s->error) return -net_error(s);
    if (s->state == SYN_SENT) return -EAGAIN;
    if (s->state != ESTABLISHED) return -ENOTCONN;
    if (s->tcp.shut_write) return -EPIPE;
    if (!len) return 0;
    if (s->tcp.flags || !s->tcp.window) return -EAGAIN;
    if (len > s->tcp.mss) len = s->tcp.mss;
    if (len > s->tcp.window) len = s->tcp.window;
    memcpy(s->tcp.tx, data, len);
    start_segment(s, ACK | PSH, len);
    return (int)len;
}

int tcp_recv(struct net_socket *s, void *data, unsigned len, int flags) {
    if (s->error) return -net_error(s);
    if (s->state == SYN_SENT) return -EAGAIN;
    if (s->state != ESTABLISHED) return -ENOTCONN;
    if (s->tcp.shut_read || !len) return 0;
    if (!s->queued) return s->tcp.eof ? 0 : -EAGAIN;
    if (len > s->queued) len = s->queued;
    memcpy(data, s->tcp.rx, len);
    if (!(flags & MSG_PEEK)) {
        s->queued -= len;
        memmove(s->tcp.rx, s->tcp.rx + len, s->queued);
        acknowledge(s); /* advertise newly available window */
    }
    return (int)len;
}

int net_shutdown(struct net_socket *s, int how) {
    if (s->proto != IPPROTO_TCP) return -EOPNOTSUPP;
    if (s->state != ESTABLISHED) return -ENOTCONN;
    if (how < SHUT_RD || how > SHUT_RDWR) return -EINVAL;
    if (how != SHUT_WR) { s->tcp.shut_read = true; s->queued = 0; }
    if (how != SHUT_RD) s->tcp.shut_write = true;
    finish_write(s);
    return 0;
}

void tcp_close(struct net_socket *s) {
    if (s->state == LISTENING) {
        for (unsigned i = 0; i < SOCKETS; i++) {
            struct net_socket *child = &sockets[i];
            if (child->proto == IPPROTO_TCP && child->tcp.listener == s) child->proto = 0;
        }
    }
    if (s->state != ESTABLISHED) { s->proto = 0; return; }
    /* The descriptor can go away before the final payload/FIN is ACKed. */
    s->tcp.detached = true;
    s->tcp.expires = net_ticks() + 15 * TICKS_PER_SECOND;
    net_shutdown(s, SHUT_RDWR);
}

void tcp_tick(void) {
    for (unsigned i = 0; i < SOCKETS; i++) {
        struct net_socket *s = &sockets[i];
        if (s->proto != IPPROTO_TCP) continue;
        if (s->tcp.detached && ((s->tcp.eof && !s->tcp.flags) || due(s->tcp.expires))) {
            s->proto = 0;
        } else if (s->tcp.flags && due(s->tcp.retry)) {
            if (s->tcp.attempts >= 6) fail(s, ETIMEDOUT);
            else transmit(s);
        }
    }
}

#ifndef AKAOS_NET_SOCKET_H
#define AKAOS_NET_SOCKET_H
#include "core.h"

#define SOCKETS 16
#define QUEUE 4
#define TCP_MSS 1460
struct datagram {
    struct endpoint source;
    unsigned length;
    uint8_t data[IP_PAYLOAD];
};
enum state { IDLE, LISTENING, SYN_SENT, SYN_RECEIVED, ESTABLISHED, FAILED };
struct net_socket {
    unsigned proto;
    struct endpoint local, peer;
    enum state state;
    int error;
    bool reuse;
    unsigned queued;
    union {
        struct { struct datagram packets[QUEUE]; unsigned first; } udp;
        struct {
            struct net_socket *listener;
            unsigned backlog;
            uint32_t seq, next, expected, retry, expires;
            unsigned attempts, flags, mss, window, length;
            bool eof, shut_read, shut_write, fin_sent, detached;
            uint8_t tx[TCP_MSS], rx[4096];
        } tcp;
    };
};
extern struct net_socket sockets[SOCKETS];
int tcp_connect(struct net_socket *s);
int tcp_send(struct net_socket *s, const void *data, unsigned len);
int tcp_recv(struct net_socket *s, void *data, unsigned len, int flags);
void tcp_close(struct net_socket *s);
#endif

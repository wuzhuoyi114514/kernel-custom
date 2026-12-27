#ifndef AKAOS_NET_H
#define AKAOS_NET_H

#include <stdint.h>
#include <stdbool.h>

/* Host-order internally. Convert at packet and sockaddr boundaries.
 * All operations run with IRQs masked on a single CPU. */
struct net_status {
    bool enabled, present, link;
    uint8_t mac[6];
    uint32_t ip, mask, gateway, dns;
    uint32_t rx, tx, drops, retries;
};
extern struct net_status net;
void net_init(bool dhcp);
void net_tick(void);  /* 100 Hz */
uint32_t net_ticks(void);

struct endpoint { uint32_t ip; uint16_t port; };
struct net_socket;
int net_open(int type, int protocol, struct net_socket **out);
void net_close(struct net_socket *s);
int net_bind(struct net_socket *s, struct endpoint local);
int net_connect(struct net_socket *s, struct endpoint remote);
int net_connected(struct net_socket *s);
int net_listen(struct net_socket *s, int backlog);
int net_accept(struct net_socket *s, struct net_socket **out);
int net_name(struct net_socket *s, bool peer, struct endpoint *out);
int net_send(struct net_socket *s, const void *data, unsigned len, const struct endpoint *to);
int net_recv(struct net_socket *s, void *data, unsigned len, struct endpoint *from, int flags);
int net_shutdown(struct net_socket *s, int how);
int net_error(struct net_socket *s);
int net_type(const struct net_socket *s);
void net_set_reuse(struct net_socket *s, bool reuse);
bool net_reuse(const struct net_socket *s);
unsigned net_ready(const struct net_socket *s);

#endif

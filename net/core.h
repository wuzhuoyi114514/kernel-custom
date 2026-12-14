#ifndef ANTIGRAVITY_NET_CORE_H
#define ANTIGRAVITY_NET_CORE_H
#include "net.h"
#include <netinet/in.h>
#include <errno.h>
#include <string.h>
#ifdef __KERNEL__
#include "memory.h"
#endif

#define IP_PAYLOAD 1480u
#define TICKS_PER_SECOND 100u
static inline bool due(uint32_t deadline) { return (int32_t)(net_ticks() - deadline) >= 0; }
static inline uint16_t get16(const uint8_t *p) { return (p[0] << 8) | p[1]; }
static inline uint32_t get32(const uint8_t *p) { return ((uint32_t)get16(p) << 16) | get16(p + 2); }
static inline void put16(uint8_t *p, uint16_t n) { p[0] = n >> 8; p[1] = n; }
static inline void put32(uint8_t *p, uint32_t n) { put16(p, n >> 16); put16(p + 2, n); }
static inline bool unicast(uint32_t ip) { return (ip >> 24) && (ip >> 24) < 224 && (ip >> 24) != 127; }

uint16_t checksum(const uint8_t *p, unsigned len, uint32_t sum);
uint16_t transport_sum(uint32_t src, uint32_t dst, unsigned proto, const uint8_t *p, unsigned len);
int ip_route(uint32_t dst, uint32_t *src);
int ip_send(uint32_t src, uint32_t dst, unsigned proto, const uint8_t *p, unsigned len);
int udp_send(struct endpoint src, struct endpoint dst, const void *data, unsigned len);
void datagram_input(unsigned proto, struct endpoint src, struct endpoint dst,
                    const uint8_t *data, unsigned len);
void tcp_input(uint32_t src, uint32_t dst, const uint8_t *p, unsigned len);
void tcp_tick(void);
void sockets_address_lost(uint32_t ip);
void dhcp_start(void);
void dhcp_tick(void);
void dhcp_input(const uint8_t *p, unsigned len);
void ip_configure(uint32_t ip, uint32_t mask, uint32_t gateway, uint32_t dns);
#endif

#ifndef AKAOS_E1000_H
#define AKAOS_E1000_H
#include <stdint.h>
#include <stdbool.h>

bool e1000_init(uint8_t mac[6]);
bool e1000_link(void);
bool e1000_send(const uint8_t *packet, unsigned size);
void e1000_poll(void (*receive)(const uint8_t *, unsigned));
#ifdef AG_NATIVE64
bool rtl8139_init(uint8_t mac[6]);
bool rtl8139_link(void);
bool rtl8139_send(const uint8_t *, unsigned);
void rtl8139_poll(void (*)(const uint8_t *, unsigned));
extern const char *nic_name;
#endif
#endif

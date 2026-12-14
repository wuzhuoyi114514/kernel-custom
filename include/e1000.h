#ifndef ANTIGRAVITY_E1000_H
#define ANTIGRAVITY_E1000_H
#include <stdint.h>
#include <stdbool.h>

bool e1000_init(uint8_t mac[6]);
bool e1000_link(void);
bool e1000_send(const uint8_t *packet, unsigned size);
void e1000_poll(void (*receive)(const uint8_t *, unsigned));
#endif

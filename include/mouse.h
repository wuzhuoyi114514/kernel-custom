#ifndef MOUSE_H
#define MOUSE_H

#include <stdint.h>

#define MOUSE_BUF_SIZE 64

struct mouse_event {
    int dx;
    int dy;
    uint8_t buttons;
    int8_t wheel; /* Uses existing ABI padding; struct remains 12 bytes. */
};

void mouse_init(void);
int  mouse_event_pop(struct mouse_event *ev);
void mouse_feed_event(int dx, int dy, uint8_t buttons);
void mouse_feed_event_ex(int dx, int dy, int wheel, uint8_t buttons);

#endif

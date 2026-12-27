#ifndef AKA_INPUT64_H
#define AKA_INPUT64_H
#include <stdbool.h>
#include <stdint.h>
#include <aka_wm.h>

/* Called under the native kernel lock, before console translation. */
bool input_key(uint8_t scan, bool extended, bool usb);
bool input_mouse(int dx, int dy, int wheel, uint8_t buttons, bool usb);
void input_grab(bool active);
bool input_pending(void);
void input_pop(struct aka_input_frame *frame);
void keyboard_reset_console(void);
void mouse_reset_console(void);
#endif

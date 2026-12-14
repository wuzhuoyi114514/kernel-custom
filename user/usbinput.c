/* QMP USB input probe: read the normal raw keyboard and mouse syscall paths. */
#include <stdint.h>
#include "syscall.h"

static void put_i(int v) {
    char b[12]; int n = 0; unsigned x;
    if (v < 0) { sys_write(1, "-", 1); x = (unsigned)(-v); }
    else x = (unsigned)v;
    do { b[n++] = (char)('0' + x % 10); x /= 10; } while (x && n < 11);
    while (n--) sys_write(1, &b[n], 1);
}
void _start(void) {
    struct mouse_event ev;
    sys_write(1, "USBINPUT READY\n", 15);
    for (;;) {
        int key = sys_read_raw();
        sys_write(1, "KEY code=", 9); put_i(key); sys_write(1, "\n", 1);
        while (sys_mouse_read(&ev) == 0) {
            sys_write(1, "MOUSE dx=", 9); put_i(ev.dx);
            sys_write(1, " dy=", 4); put_i(ev.dy);
            sys_write(1, " buttons=", 9); put_i(ev.buttons);
            sys_write(1, " wheel=", 7); put_i(ev.wheel);
            sys_write(1, "\n", 1);
        }
        sys_write(1, "USBINPUT IDLE\n", 14);
        if (key == 'q') sys_exit(0);
    }
}

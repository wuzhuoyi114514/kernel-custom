#ifndef AKA_WM_H
#define AKA_WM_H
#include <stdint.h>

/* Stage4 /dev/tty extension. Acquire on an O_RDWR descriptor. Last close
 * releases the display and restores the text console, even after a crash. */
#define AKA_WM_ACQUIRE 0x4110u /* out: struct aka_wm_mode */
#define AKA_WM_PRESENT 0x4111u /* in: pointer to width * height XRGB8888 pixels */
#define AKA_WM_INPUT   0x4113u /* out: one frame, waits unless O_NONBLOCK */
struct aka_wm_mode {
    uint32_t width, height;
};

/* Linux evdev type/code/value numbering. Each frame ends with SYN_REPORT.
 * SYN_DROPPED resets all keys/buttons before replaying held inputs. */
struct aka_input_event {
    uint16_t type, code;
    int32_t value;
};
struct aka_input_frame {
    uint32_t time_ms, count;
    struct aka_input_event events[12]; /* X, Y, wheel, eight buttons, SYN */
};
#endif

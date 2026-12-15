#ifndef AG_SEAT_KEYS_H
#define AG_SEAT_KEYS_H
/* The console delivers translated bytes. Reconstruct evdev key pairs for
 * wl_keyboard.NO_KEYMAP clients using the native US keyboard layout. */
static const char unshifted[] = "\0\0331234567890-=\b\tqwertyuiop[]\n\0asdfghjkl;'\140\0\\zxcvbnm,./\0*\0 ";
static const char shifted[] = "\0\033!@#$%^&*()_+\b\tQWERTYUIOP{}\n\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
static inline int key_char(unsigned code,bool shift) {
    if (code==103) return 17;
    if (code==108) return 18;
    if (code==105) return 19;
    if (code==106) return 20;
    return code<sizeof(unshifted) ? (shift?shifted:unshifted)[code] : 0;
}
#endif

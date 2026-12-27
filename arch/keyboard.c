/*
 * arch/keyboard.c - PS/2 keyboard driver.
 *
 * Handles scancode translation and buffer management for the PS/2 keyboard.
 * Supports modifier keys (Ctrl, Shift, Alt), printable characters, and
 * cursor/navigation keys. Uses a circular buffer of KBD_BUF_SIZE (128) chars.
 */

#include <stdint.h>
#include "debug.h"
#include "io.h"
#include "keyboard.h"
#include "usb.h"
#ifdef AG_NATIVE64
#include <input64.h>
#endif

static uint32_t ps2_initialized;
static volatile uint32_t ps2_scancodes;
static volatile uint32_t usb_scancodes;

void keyboard_get_status(struct keyboard_status *status) {
  if (!status) return;
  status->ps2_initialized = ps2_initialized;
  status->ps2_scancodes = ps2_scancodes;
  status->usb_scancodes = usb_scancodes;
}

/* Missing i8042 hardware (common on USB-only PCs) must not stall boot. */
static int ps2_wait(uint8_t mask, uint8_t value) {
  for (uint32_t i = 0; i < 100000; i++) {
    uint8_t status = inb(0x64);
    if (status == 0xFF) return 0;
    if ((status & mask) == value) return 1;
    __asm__ __volatile__("pause");
  }
  return 0;
}

void keyboard_init(void) {
  ps2_initialized = 0;
  if (!ps2_wait(2, 0)) goto absent;
  for (uint32_t i = 0; i < 256 && (inb(0x64) & 1); i++) inb(0x60);
  outb(0x64, 0xAE);
  if (!ps2_wait(2, 0)) goto absent;
  outb(0x64, 0x20);
  if (!ps2_wait(1, 1)) goto absent;
  uint8_t config = inb(0x60);
  if (!ps2_wait(2, 0)) goto absent;
  outb(0x64, 0x60);
  if (!ps2_wait(2, 0)) goto absent;
  outb(0x60, (config | 0x41u) & ~0x10u); /* IRQ1, Set-1 translation */
  if (!ps2_wait(2, 0)) goto absent;
  outb(0x60, 0xF4);
  if (!ps2_wait(1, 1) || inb(0x60) != 0xFA) goto absent;
  ps2_initialized = 1;
  dbg_msg("keyboard", "PS/2 initialized");
  return;
absent:
  dbg_msg("keyboard", "PS/2 unavailable, continuing boot");
}

/* Legacy PC reset for systems whose FADT has no reset register. */
int keyboard_request_reset(void) {
  if (!ps2_initialized || !ps2_wait(2, 0)) return 0;
  dbg_msg("keyboard", "reboot via i8042");
  outb(0x64, 0xFE);
  return 1;
}

/* Scan-code to ASCII mapping for normal (non-shifted) keys. */
static const char scan_code_map_normal[128] = {
  0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
  '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
  0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\',
  'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ',
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.'
};

/* Scan-code to ASCII mapping for shifted keys. */
static const char scan_code_map_shift[128] = {
  0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
  '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
  0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|',
  'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' ',
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.'
};

/* Modifier key state tracking. */
static int g_lshift_down = 0;
static int g_rshift_down = 0;
static int g_lctrl_down = 0;
static int g_rctrl_down = 0;
static int g_lalt_down = 0;
static int g_ralt_down = 0;
static int g_key_down[128] = {0};
/* Keep the original numeric keypad behavior until Num Lock is pressed.
 * These bits also match the HID keyboard LED usage order. */
static uint8_t g_leds = 1;
struct keyboard_prefix {
  uint8_t e0, pause_bytes;
};
static struct keyboard_prefix ps2_prefix, usb_prefix;

uint8_t keyboard_get_leds(void) {
  return g_leds;
}

#define KBD_BUF_SIZE 128
static volatile int kbd_head = 0;
static volatile int kbd_tail = 0;
static char kbd_buffer[KBD_BUF_SIZE];

#ifdef AG_NATIVE64
void keyboard_reset_console(void) {
  kbd_tail = kbd_head;
  g_lshift_down = g_rshift_down = g_lctrl_down = g_rctrl_down = 0;
  g_lalt_down = g_ralt_down = 0;
  for (unsigned i = 0; i < 128; ++i) g_key_down[i] = 0;
}
#endif

/* Push a character into the keyboard buffer. Returns 0 on success, -1 if full. */
int keyboard_buffer_push(char c) {
  int next = (kbd_head + 1) % KBD_BUF_SIZE;
  if (next != kbd_tail) {
    kbd_buffer[kbd_head] = c;
    kbd_head = next;
    return 0;
  }
  return -1;
}

int keyboard_pending(void) { return kbd_head != kbd_tail; }

/* Pop a character from the keyboard buffer. Returns 0 if empty. */
char keyboard_buffer_pop(void) {
  usb_poll();
  if (kbd_head == kbd_tail) return 0;
  char c = kbd_buffer[kbd_tail];
  kbd_tail = (kbd_tail + 1) % KBD_BUF_SIZE;
  return c;
}

int keyboard_take_interrupt(void) {
  usb_poll();
  for (int index = kbd_tail; index != kbd_head; index = (index + 1) % KBD_BUF_SIZE) {
    if (kbd_buffer[index] == 3) {
      kbd_tail = (index + 1) % KBD_BUF_SIZE;
      return 1;
    }
  }
  return 0;
}

/* Parse a modifier scancode and update global state. Returns 1 if handled. */
static int keyboard_parse_modifier(uint8_t scancode, int e0_flag)
{
  if (e0_flag) {
    switch (scancode) {
      case 0x1D: g_rctrl_down = 1;  break;
      case 0x9D: g_rctrl_down = 0; break;
      case 0x38: g_ralt_down  = 1; break;
      case 0xB8: g_ralt_down  = 0; break;
      default:   return 0;
    }
    return 1;
  }
  switch (scancode) {
    case 0x2A: g_lshift_down = 1; break;
    case 0x36: g_rshift_down = 1; break;
    case 0xAA: g_lshift_down = 0; break;
    case 0xB6: g_rshift_down = 0; break;
    case 0x1D: g_lctrl_down  = 1; break;
    case 0x9D: g_lctrl_down  = 0; break;
    case 0x38: g_lalt_down   = 1; break;
    case 0xB8: g_lalt_down   = 0; break;
    default:   return 0;
  }
  return 1;
}

static int keyboard_parse_lock(uint8_t scancode) {
  uint8_t key = scancode & 0x7Fu, mask;
  switch (key) {
    case 0x45: mask = 1; break; /* Num Lock */
    case 0x3A: mask = 2; break; /* Caps Lock */
    case 0x46: mask = 4; break; /* Scroll Lock */
    default: return 0;
  }
  if (scancode & 0x80u) g_key_down[key] = 0;
  else {
    if (!g_key_down[key]) g_leds ^= mask;
    g_key_down[key] = 1;
  }
  return 1;
}

/* The shell's existing navigation encoding, shared by the cursor keypad. */
static void keyboard_handle_special(uint8_t scancode) {
  switch (scancode) {
    case 0x48: keyboard_buffer_push(0x11); break; /* Up */
    case 0x50: keyboard_buffer_push(0x12); break; /* Down */
    case 0x4B: keyboard_buffer_push(0x13); break; /* Left */
    case 0x4D: keyboard_buffer_push(0x14); break; /* Right */
    case 0x1C: keyboard_buffer_push('\n'); break; /* Keypad Enter */
    case 0x35: keyboard_buffer_push('/'); break;  /* Keypad slash */
    default: break;
  }
}

/* Handle a printable key scancode, translate to character, and push to buffer. */
static void keyboard_handle_printable(uint8_t scancode)
{
  if (scancode >= 0x80) {
    /* Key release: scancode - 0x80 is the make code. */
    int key = scancode - 0x80;
    if (key < 128)
      g_key_down[key] = 0;
    return;
  }

  if (scancode >= 128) return;

  g_key_down[scancode] = 1;

  int shift = g_lshift_down || g_rshift_down;
  int ctrl  = g_lctrl_down  || g_rctrl_down;
  if (scancode >= 0x47 && scancode <= 0x53 &&
      scancode != 0x4A && scancode != 0x4E &&
      !((g_leds & 1u) ^ shift)) {
    keyboard_handle_special(scancode);
    return;
  }
  const char *map = shift ? scan_code_map_shift : scan_code_map_normal;
  char c = map[scancode];
  if (g_leds & 2u) {
    if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    else if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  }

  if (ctrl && c >= 'a' && c <= 'z') {
    c = c - 'a' + 1;
  } else if (ctrl && c >= 'A' && c <= 'Z') {
    c = c - 'A' + 1;
  }

  if (c != 0) {
    keyboard_buffer_push(c);
  }
}

static void keyboard_process_scancode(uint8_t scancode, struct keyboard_prefix *prefix) {
  /* Pause uses E1 1D 45 E1 9D C5 in Set 1. Its embedded Ctrl/Num Lock
   * codes must not change modifier or lock state. */
  if (prefix->pause_bytes) {
    prefix->pause_bytes--;
    return;
  }
  if (scancode == 0xE1) {
    prefix->e0 = 0;
    prefix->pause_bytes = 5;
    return;
  }
  if (scancode == 0xE0) {
    prefix->e0 = 1;
    return;
  }
#ifdef AG_NATIVE64
  if (input_key(scancode, prefix->e0, prefix == &usb_prefix)) {
    prefix->e0 = 0;
    return;
  }
#endif
  if (prefix->e0) {
    prefix->e0 = 0;
    if (!keyboard_parse_modifier(scancode, 1)) keyboard_handle_special(scancode);
  } else if (!keyboard_parse_modifier(scancode, 0) && !keyboard_parse_lock(scancode)) {
    keyboard_handle_printable(scancode);
  }
}

/*
 * Main keyboard interrupt handler. Called from the PS/2 IRQ (vector 0x21).
 * Reads a scancode from port 0x60 and dispatches to appropriate handlers.
 */
void keyboard_handler(void) {
  uint8_t status = inb(0x64);
  /* A stale IRQ1 may arrive while an AUX byte is waiting for IRQ12. */
  if (status == 0xFF || !(status & 0x01) || (status & 0x20)) return;
  uint8_t scancode = inb(0x60);
  if (status & 0xC0) {
    ps2_prefix.e0 = ps2_prefix.pause_bytes = 0;
    return;
  }
  /* Count accepted bytes (including prefixes and key releases), independently
   * of native USB injection and whether a byte produces a character. */
  ps2_scancodes++;
  keyboard_process_scancode(scancode, &ps2_prefix);
  /* The assembly IRQ wrapper acknowledges the PIC. */
}

/* Allow other input sources (e.g. USB HID) to inject PS/2 Set-1 scancodes
 * into the same keyboard path used by the PS/2 driver. */
void keyboard_feed_scancode(uint8_t scancode) {
  usb_scancodes++;
  keyboard_process_scancode(scancode, &usb_prefix);
}

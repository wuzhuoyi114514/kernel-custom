/* Exercise production editors against the real GOP console. Expected pixels
 * come from rendering each final line directly, without any editing operations.
 * Comparing the entire padded framebuffer also catches stale tails/carets. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <setjmp.h>
#include <string.h>
#include "fb.h"
#include "fbcon.h"
#include "vga.h"
#include "tty.h"

#define COLUMNS 32
#define ROWS 24
#define WIDTH (COLUMNS * FBCON_FONT_W + 3)
#define HEIGHT (ROWS * FBCON_FONT_H + 3)
#define STRIDE (WIDTH + 5)
#define SENTINEL 0xDECAFBADu
static uint32_t pixels[HEIGHT][STRIDE];
static uint32_t actual[HEIGHT][STRIDE];
bool g_fb_ready = true;
char g_cwd_path[128] = "/";
static const unsigned char *keys;
static size_t key_count, key_index;
static jmp_buf input_exhausted;
static char commands[64][256];
static unsigned command_count;
static const char *case_name;

uint32_t fb_get_width(void) { return WIDTH; }
uint32_t fb_get_height(void) { return HEIGHT; }
uint32_t fb_get_pitch(void) { return sizeof(pixels[0]); }
uint8_t *fb_get_base(void) { return (uint8_t *)pixels; }
uint32_t fb_native_color(uint32_t color) { return color; }
bool fb_is_ready(void) { return g_fb_ready; }
void fb_putpixel(int x, int y, uint32_t color) {
    assert(x >= 0 && x < WIDTH && y >= 0 && y < HEIGHT);
    pixels[y][x] = color;
}
void vga_putc(char c) { fbcon_putc(c); }
void vga_puts(const char *text) { fbcon_puts(text); }
void vga_set_color(uint8_t fg, uint8_t bg) { fbcon_set_color(fg, bg); }
void serial_putc(char c) { (void)c; }

static char keyboard_buffer_pop(void) {
    if (key_index == key_count) longjmp(input_exhausted, 1);
    assert(keys[key_index] != 0); /* A real empty read would execute HLT. */
    return (char)keys[key_index++];
}

static void handle_command(char *line) {
    assert(command_count < sizeof(commands) / sizeof(commands[0]));
    assert(strlen(line) < sizeof(commands[0]));
    strcpy(commands[command_count++], line);
}

#include "production_shell.inc"
#include "production_tty.inc"

static void reset_framebuffer(void) {
    fbcon_set_cursor_visible(false);
    for (int y = 0; y < HEIGHT; y++)
        for (int x = 0; x < STRIDE; x++) pixels[y][x] = SENTINEL;
    fbcon_init();
    fbcon_reset_color();
    fbcon_clear();
}

static void check_pixels(void) {
    if (memcmp(actual, pixels, sizeof(pixels)) != 0) {
        fprintf(stderr, "FAIL: %s: edited text/caret differs from direct rendering\n", case_name);
        assert(0);
    }
    for (int y = 0; y < HEIGHT; y++)
        for (int x = WIDTH; x < STRIDE; x++) assert(pixels[y][x] == SENTINEL);
}

static void rewind_from_end(const char *line, int position) {
    assert(position >= 0 && (size_t)position <= strlen(line));
    for (int i = (int)strlen(line); i > position; i--) fbcon_putc(0x7F);
}

static void expect_shell(const char *line, int position) {
    memcpy(actual, pixels, sizeof(pixels));
    reset_framebuffer();
    for (unsigned i = 0; i < command_count; i++) {
        shell_emit_prompt();
        vga_puts(commands[i]);
        vga_putc('\n');
    }
    shell_emit_prompt();
    vga_puts(line);
    rewind_from_end(line, position);
    fbcon_set_cursor_visible(true);
    check_pixels();
}

static void shell_case(const char *name, const unsigned char *input, size_t size,
                       const char *expected, int position) {
    case_name = name;
    reset_framebuffer();
    memset(g_history, 0, sizeof(g_history));
    g_history_count = 0;
    g_history_idx = 0;
    g_shell_needs_reset = 1;
    command_count = 0;
    keys = input;
    key_count = size;
    key_index = 0;
    if (setjmp(input_exhausted) == 0) shell_loop();
    assert(key_index == key_count);
    expect_shell(expected, position);
}

#define SHELL_CASE(name, input, expected, position) \
    shell_case(name, (const unsigned char *)(input), sizeof(input) - 1, expected, position)

static void test_shell(void) {
    SHELL_CASE("backspace at end", "abc\b", "ab", 2);
    SHELL_CASE("empty/backspace prompt boundary", "\babc\b\b\b\b", "", 0);
    SHELL_CASE("backspace in middle", "abcd\023\023\b", "acd", 1);
    SHELL_CASE("insert in middle", "abcd\023\023X", "abXcd", 3);
    SHELL_CASE("arrow bounds and right at start",
               "\024ab\024\024\024\023\023\023\023\024z", "azb", 2);
    SHELL_CASE("ignore unhandled controls", "a\t\001\377b", "ab", 2);
    SHELL_CASE("backspace immediately after wrap", "abcdefghijklmnopqrstuv\b",
               "abcdefghijklmnopqrstu", 21);
    SHELL_CASE("middle edit across wrap",
               "abcdefghijklmnopqrstuvwxyz0123456789\023\023\023\bX",
               "abcdefghijklmnopqrstuvwxyz012345X789", 33);
    SHELL_CASE("history shorter than a partially edited draft",
               "first-command\nsecond\ndraft-with-a-long-tail\023\023\021", "second", 6);
    assert(command_count == 2);
    assert(strcmp(commands[0], "first-command") == 0);
    assert(strcmp(commands[1], "second") == 0);
    SHELL_CASE("history up/down clears whole draft",
               "first-command\nsecond\ndraft-with-tail\023\023\021\021\022\022\022", "", 0);
    SHELL_CASE("history boundaries", "\021\022", "", 0);
    SHELL_CASE("submit full command from middle", "abcdef\023\023\n", "", 0);
    assert(command_count == 1 && strcmp(commands[0], "abcdef") == 0);
    SHELL_CASE("submit wrapped command from first row",
               "abcdefghijklmnopqrstuvwxyz0123456789\023\023\023\023\023\023\023\023\023\023\n", "", 0);
    assert(command_count == 1 && strcmp(commands[0], "abcdefghijklmnopqrstuvwxyz0123456789") == 0);

    unsigned char input[SHELL_BUF_SIZE + 6];
    char expected[SHELL_BUF_SIZE];
    memset(input, 'a', SHELL_BUF_SIZE - 1);
    memcpy(input + SHELL_BUF_SIZE - 1, "b\024\bX", 4);
    memset(expected, 'a', SHELL_BUF_SIZE - 2);
    expected[SHELL_BUF_SIZE - 2] = 'X';
    expected[SHELL_BUF_SIZE - 1] = '\0';
    shell_case("full buffer rejects excess then accepts replacement", input,
               SHELL_BUF_SIZE + 3, expected, SHELL_BUF_SIZE - 1);

    SHELL_CASE("consecutive history duplicates remain a single entry",
               "same\nsame\nother\n\021\021", "same", 4);
    assert(g_history_count == 2);
    unsigned char history[(MAX_HISTORY + 5) * 4 + MAX_HISTORY + 5];
    size_t count = 0;
    for (unsigned i = 0; i < MAX_HISTORY + 5; i++) {
        history[count++] = 'h';
        history[count++] = (unsigned char)('0' + i / 10);
        history[count++] = (unsigned char)('0' + i % 10);
        history[count++] = '\n';
    }
    memset(history + count, 0x11, MAX_HISTORY + 5);
    count += MAX_HISTORY + 5;
    shell_case("full history ring retains newest entries", history, count, "h05", 3);
    assert(g_history_count == MAX_HISTORY && g_history_idx == 0);
}

static void tty_case(const char *name, const unsigned char *input, size_t size,
                     const char *expected, int position, bool submit) {
    case_name = name;
    reset_framebuffer();
    tty_init();
    vga_puts("TTY> ");
    keys = input;
    key_count = size;
    key_index = 0;
    char result[TTY_LINE_SIZE + 2];
    if (setjmp(input_exhausted) == 0) {
        int length = tty_read(result, sizeof(result));
        assert(submit);
        assert(length == (int)strlen(expected) + 1);
        assert(memcmp(result, expected, strlen(expected)) == 0);
        assert(result[length - 1] == '\n' && result[length] == '\0');
    } else {
        assert(!submit);
    }
    assert(key_index == key_count);
    memcpy(actual, pixels, sizeof(pixels));
    reset_framebuffer();
    vga_puts("TTY> ");
    vga_puts(expected);
    if (submit) vga_putc('\n');
    else {
        rewind_from_end(expected, position);
        fbcon_set_cursor_visible(true);
    }
    check_pixels();
}

#define TTY_CASE(name, input, expected, position, submit) \
    tty_case(name, (const unsigned char *)(input), sizeof(input) - 1, expected, position, submit)

static void test_tty(void) {
    TTY_CASE("TTY end backspace caret", "abc\b", "ab", 2, false);
    TTY_CASE("TTY submitted backspace", "abc\b\n", "ab", 2, true);
    TTY_CASE("TTY middle backspace caret", "abcd\023\023\b", "acd", 1, false);
    TTY_CASE("TTY middle insert caret", "abcd\023\023X", "abXcd", 3, false);
    TTY_CASE("TTY arrow bounds", "\024ab\024\023\023\023\024X\n", "aXb", 2, true);
    TTY_CASE("TTY Ctrl-U from middle", "long-draft-with-tail\023\023\025X", "X", 1, false);
    TTY_CASE("TTY prompt boundary", "\babc\b\b\b\b\n", "", 0, true);
    TTY_CASE("TTY wrap backspace", "abcdefghijklmnopqrstuvwxyz1\b", "abcdefghijklmnopqrstuvwxyz", 26, false);
    TTY_CASE("TTY submit whole wrapped line from middle",
             "abcdefghijklmnopqrstuvwxyz0123456789\023\023\023\n",
             "abcdefghijklmnopqrstuvwxyz0123456789", 36, true);
    TTY_CASE("TTY ignore other control keys", "a\021\022\001\377b\n", "ab", 2, true);
    TTY_CASE("TTY Ctrl-U erases wrapped tail from middle",
             "abcdefghijklmnopqrstuvwxyz0123456789\023\023\025X", "X", 1, false);
    unsigned char input[TTY_LINE_SIZE + 4];
    char expected[TTY_LINE_SIZE];
    memset(input, 'a', TTY_LINE_SIZE - 1);
    memcpy(input + TTY_LINE_SIZE - 1, "b\024\bX\n", 5);
    memset(expected, 'a', TTY_LINE_SIZE - 2);
    expected[TTY_LINE_SIZE - 2] = 'X';
    expected[TTY_LINE_SIZE - 1] = '\0';
    tty_case("TTY full buffer rejects excess then accepts replacement", input,
             sizeof(input), expected, TTY_LINE_SIZE - 1, true);
}

int main(void) {
    test_shell();
    test_tty();
    puts("PASS: kernel shell and TTY editing, cursor pixels, history, wrap and input bounds");
    return 0;
}

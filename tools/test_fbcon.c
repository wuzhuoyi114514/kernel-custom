/* Pixel-level regressions for the production console. The padded framebuffer
 * and partial glyph row/column also catch accidental writes outside text. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fbcon.h"
#include "fb.h"
#include "panic.h"
#include "vga.h"

#define WIDTH (4 * FBCON_FONT_W + 3)
#define HEIGHT (3 * FBCON_FONT_H + 3)
#define STRIDE (WIDTH + 5)
#define SENTINEL 0xDECAFBADu
static uint32_t pixels[HEIGHT][STRIDE];
static uint32_t snapshot[HEIGHT][STRIDE];
static uint8_t *base = (uint8_t *)pixels;
static uint32_t pitch = sizeof(pixels[0]);
static uint32_t screen_width = WIDTH, screen_height = HEIGHT;
static bool red_first;
static unsigned color_conversions;
bool g_fb_ready;

uint32_t fb_get_width(void) { return screen_width; }
uint32_t fb_get_height(void) { return screen_height; }
uint32_t fb_get_pitch(void) { return pitch; }
uint8_t *fb_get_base(void) { return base; }

uint32_t fb_native_color(uint32_t color) {
    color_conversions++;
    if (!red_first) return color;
    return (color & 0xFF00FF00u) | ((color & 0xFFu) << 16) |
           ((color >> 16) & 0xFFu);
}

static uint32_t native_color(uint32_t color) { return fb_native_color(color); }

void fb_putpixel(int x, int y, uint32_t color) {
    assert(x >= 0 && (uint32_t)x < screen_width);
    assert(y >= 0 && (uint32_t)y < screen_height);
    pixels[y][x] = native_color(color);
}

static void check_padding(void) {
    for (int y = 0; y < HEIGHT; y++)
        for (int x = 0; x < STRIDE; x++)
            if ((uint32_t)y >= screen_height || (uint32_t)x >= screen_width)
                assert(pixels[y][x] == SENTINEL);
}

static void reset(bool rgb) {
    fbcon_set_cursor_visible(false);
    red_first = rgb;
    g_fb_ready = true;
    screen_width = WIDTH;
    screen_height = HEIGHT;
    for (int y = 0; y < HEIGHT; y++)
        for (int x = 0; x < STRIDE; x++) pixels[y][x] = SENTINEL;
    fbcon_init();
    fbcon_clear();
    check_padding();
}

/* Assert the entire framebuffer: only the expected underline can differ from
 * the snapshot. This catches ghost cursors and damage to existing glyphs. */
static void expect_cursor(int col, int row, uint32_t color) {
    int top = (row + 1) * FBCON_FONT_H - 2;
    int left = col * FBCON_FONT_W;
    for (int y = 0; y < HEIGHT; y++) {
        for (int x = 0; x < STRIDE; x++) {
            uint32_t expected = snapshot[y][x];
            if (y >= top && y < top + 2 &&
                x >= left && x < left + FBCON_FONT_W)
                expected = native_color(color);
            assert(pixels[y][x] == expected);
        }
    }
    check_padding();
}

static void test_cursor_preserves_glyphs(bool rgb) {
    reset(rgb);
    fbcon_set_color(COLOR_RED, COLOR_BLUE);
    fbcon_puts("AB");
    fbcon_putc(0x7F); /* Non-destructive left: caret now covers B. */
    memcpy(snapshot, pixels, sizeof(pixels));
    fbcon_set_cursor_visible(true);
    expect_cursor(1, 0, 0x00AA0000);
    for (int i = 0; i < 3; i++) {
        fbcon_update_cursor();
        expect_cursor(1, 0, 0x00AA0000);
    }
    fbcon_putc(0x7F);
    expect_cursor(0, 0, 0x00AA0000);
    fbcon_putc(0x18); /* Right moves back onto B without erasing A. */
    expect_cursor(1, 0, 0x00AA0000);
    fbcon_set_color(COLOR_YELLOW, COLOR_BLUE);
    expect_cursor(1, 0, 0x00FFFF00);
    fbcon_reset_color();
    expect_cursor(1, 0, 0x00FFFFFF);
    fbcon_set_cursor_visible(false);
    assert(memcmp(pixels, snapshot, sizeof(pixels)) == 0);
}

static void test_edit_and_wrap(void) {
    reset(false);
    fbcon_set_cursor_visible(true);
    fbcon_puts("AB");
    fbcon_putc('\b');
    fbcon_set_cursor_visible(false);
    memcpy(snapshot, pixels, sizeof(pixels));
    for (int y = 0; y < FBCON_FONT_H; y++)
        for (int x = FBCON_FONT_W; x < 2 * FBCON_FONT_W; x++)
            assert(pixels[y][x] == 0); /* Backspace really erased B. */
    fbcon_set_cursor_visible(true);
    expect_cursor(1, 0, 0x00FFFFFF);
    fbcon_puts("BCD"); /* Four columns: caret wraps to row 1. */
    fbcon_set_cursor_visible(false);
    for (int y = FBCON_FONT_H; y < HEIGHT; y++)
        for (int x = 0; x < WIDTH; x++) assert(pixels[y][x] == 0);
    memcpy(snapshot, pixels, sizeof(pixels));
    fbcon_set_cursor_visible(true);
    expect_cursor(0, 1, 0x00FFFFFF);
    fbcon_putc(0x7F);
    expect_cursor(3, 0, 0x00FFFFFF);
    fbcon_putc(0x18);
    expect_cursor(0, 1, 0x00FFFFFF);
    fbcon_putc('\t');
    expect_cursor(0, 2, 0x00FFFFFF);
    fbcon_set_cursor_visible(false);
    assert(memcmp(pixels, snapshot, sizeof(pixels)) == 0);
}

static void test_clear_and_scroll(bool rgb) {
    reset(rgb);
    fbcon_set_color(COLOR_RED, COLOR_BLUE);
    fbcon_clear();
    fbcon_puts("A\nB\nC");
    memcpy(snapshot, pixels, sizeof(pixels));
    fbcon_set_cursor_visible(true);
    fbcon_putc('\n');
    fbcon_set_cursor_visible(false);
    for (int y = 0; y < 2 * FBCON_FONT_H; y++)
        assert(memcmp(pixels[y], snapshot[y + FBCON_FONT_H],
                      WIDTH * sizeof(uint32_t)) == 0);
    for (int y = 2 * FBCON_FONT_H; y < 3 * FBCON_FONT_H; y++)
        for (int x = 0; x < WIDTH; x++)
            assert(pixels[y][x] == native_color(0x000000AA));
    /* The partial row below the text grid never participates in scrolling. */
    for (int y = 3 * FBCON_FONT_H; y < HEIGHT; y++)
        assert(memcmp(pixels[y], snapshot[y], sizeof(pixels[y])) == 0);
    memcpy(snapshot, pixels, sizeof(pixels));
    fbcon_set_cursor_visible(true);
    expect_cursor(0, 2, 0x00AA0000);
    fbcon_clear();
    fbcon_set_cursor_visible(false);
    for (int y = 0; y < HEIGHT; y++)
        for (int x = 0; x < WIDTH; x++)
            assert(pixels[y][x] == native_color(0x000000AA));
    memcpy(snapshot, pixels, sizeof(pixels));
    fbcon_set_cursor_visible(true);
    expect_cursor(0, 0, 0x00AA0000);
    fbcon_set_cursor_visible(false);
    check_padding();
}

static void test_small_or_absent_framebuffer(void) {
    reset(false);
    for (int y = 0; y < HEIGHT; y++)
        for (int x = 0; x < STRIDE; x++) pixels[y][x] = SENTINEL;
    screen_width = FBCON_FONT_W - 1;
    screen_height = FBCON_FONT_H - 1;
    memcpy(snapshot, pixels, sizeof(pixels));
    fbcon_set_cursor_visible(true);
    fbcon_puts("small\n\b\t");
    fbcon_set_cursor_visible(false);
    assert(memcmp(pixels, snapshot, sizeof(pixels)) == 0);
    g_fb_ready = false;
    fbcon_set_cursor_visible(true);
    fbcon_puts("absent");
    fbcon_set_cursor_visible(false);
    assert(memcmp(pixels, snapshot, sizeof(pixels)) == 0);
}

/* Applying the same stream in differently sized writes must preserve editing,
 * wrapping, old cell colors and the caret. Batch boundaries are not newlines. */
static void exercise_stream(bool batched) {
    static const unsigned char streams[][25] = {
        "AB\nCD\nEF\nGHIJK\nLM",
        "\rQ\177R\030S\bT\tU\nV\nW\n",
        "1234\b\bXY\rZ\n\n!\n?\n",
        { 'A', 0, 0xFF, '\n', '\b', 'B', 0x7F, 'C', '\n', 0 }
    };
    static const unsigned lengths[] = { 17, 15, 16, 9 };
    static const uint8_t foreground[] = { COLOR_RED, COLOR_GREEN, COLOR_WHITE, COLOR_YELLOW };
    static const uint8_t background[] = { COLOR_BLUE, COLOR_RED, COLOR_GREEN, COLOR_BLACK };
    fbcon_set_cursor_visible(true);
    for (unsigned round = 0; round < 12; round++) {
        for (unsigned stream = 0; stream < 4; stream++) {
            fbcon_set_color(foreground[stream], background[stream]);
            if (batched) fbcon_write((const char *)streams[stream], lengths[stream]);
            else for (unsigned i = 0; i < lengths[stream]; i++)
                fbcon_putc((char)streams[stream][i]);
        }
    }
}

static void test_batch_matches_character_writes(bool rgb) {
    reset(rgb);
    exercise_stream(false);
    memcpy(snapshot, pixels, sizeof(pixels));
    reset(rgb);
    exercise_stream(true);
    assert(memcmp(pixels, snapshot, sizeof(pixels)) == 0);
    check_padding();
}

static void assert_one_scroll(uint32_t bg) {
    for (int y = 0; y < 2 * FBCON_FONT_H; y++)
        assert(memcmp(pixels[y], snapshot[y + FBCON_FONT_H], WIDTH * sizeof(uint32_t)) == 0);
    for (int y = 2 * FBCON_FONT_H; y < 3 * FBCON_FONT_H; y++)
        for (int x = 0; x < WIDTH; x++) assert(pixels[y][x] == native_color(bg));
    for (int y = 3 * FBCON_FONT_H; y < HEIGHT; y++)
        assert(memcmp(pixels[y], snapshot[y], sizeof(pixels[y])) == 0);
    check_padding();
}

static void test_many_colored_scrolls(bool rgb) {
    static const uint8_t fg[] = { COLOR_RED, COLOR_GREEN, COLOR_WHITE };
    static const uint8_t bg[] = { COLOR_BLUE, COLOR_RED, COLOR_GREEN };
    static const uint32_t rgb_bg[] = { 0x000000AA, 0x00AA0000, 0x0000AA00 };
    reset(rgb);
    fbcon_set_color(COLOR_RED, COLOR_BLUE);
    fbcon_clear();
    fbcon_puts("A\nB\n");
    /* More rotations than the visible row count expose stale ring slots.
     * Compare all pixels so the three partial right-edge columns must follow
     * their original row backgrounds rather than the current drawing color. */
    for (unsigned i = 0; i < 37; i++) {
        fbcon_set_cursor_visible(false);
        fbcon_set_color(fg[i % 3], bg[i % 3]);
        fbcon_putc((char)('A' + i % 26));
        memcpy(snapshot, pixels, sizeof(pixels));
        fbcon_set_cursor_visible(true);
        fbcon_putc('\n');
        fbcon_set_cursor_visible(false);
        assert_one_scroll(rgb_bg[i % 3]);
    }
}

static void test_graphics_invalidation(bool rgb) {
    reset(rgb);
    fbcon_set_color(COLOR_YELLOW, COLOR_BLUE);
    fbcon_puts("A\nB\nC");
    fbcon_set_cursor_visible(true);
    fbcon_invalidate();
    /* A window or direct framebuffer writer paints arbitrary pixels after
     * relinquishing text ownership, including where the caret had been. */
    for (int y = 0; y < HEIGHT; y++)
        for (int x = 0; x < WIDTH; x++)
            pixels[y][x] = (uint32_t)(y * WIDTH + x) * 0x010203u;
    memcpy(snapshot, pixels, sizeof(pixels));
    fbcon_putc('\n');
    fbcon_set_cursor_visible(false);
    assert_one_scroll(0xAA);

    /* Clearing returns ownership to text and restores the optimized path. */
    fbcon_clear();
    static const char burst[] = "A\nB\nC\nD\nE\nF\nG\nH\n";
    fbcon_write(burst, sizeof(burst) - 1);
    memcpy(snapshot, pixels, sizeof(pixels));
    reset(rgb);
    fbcon_set_color(COLOR_YELLOW, COLOR_BLUE);
    fbcon_clear();
    fbcon_write(burst, sizeof(burst) - 1);
    assert(memcmp(pixels, snapshot, sizeof(pixels)) == 0);
}

static void test_large_batch_renders_only_final_screen(bool rgb) {
    static char burst[2048 * 2];
    for (unsigned i = 0; i < 2048; i++) {
        burst[i * 2] = (char)('A' + i % 26);
        burst[i * 2 + 1] = '\n';
    }
    reset(rgb);
    unsigned before = color_conversions;
    fbcon_write(burst, sizeof(burst));
    unsigned batch_conversions = color_conversions - before;
    /* At most one fg/bg conversion per final glyph and one per row edge.
     * This bounds device rendering by the visible screen, not 2048 scrolls. */
    assert(batch_conversions <= 3u * (4u * 2u + 1u));
    memcpy(snapshot, pixels, sizeof(pixels));
    reset(rgb);
    before = color_conversions;
    for (unsigned i = 0; i < sizeof(burst); i++) fbcon_putc(burst[i]);
    assert(color_conversions - before > batch_conversions);
    assert(memcmp(pixels, snapshot, sizeof(pixels)) == 0);
    check_padding();
}

static void test_panic_screen(unsigned w, unsigned h, bool rgb) {
    char path[256];
    memset(path, 'x', sizeof(path) - 1);
    path[sizeof(path) - 1] = 0;
    const struct panic_report report = {
        .reason = "five-level firmware paging unsupported",
        .fields = {{"Init path", path}, {"Root", "/dev/nvme0n1"},
                   {"Errno", "2 (ENOENT)  File not found"}, {"Last", "still visible"}},
    };
    unsigned stride = w + 5;
    uint32_t *frame = malloc(h * stride * sizeof(*frame));
    assert(frame);
    for (unsigned i = 0; i < h * stride; i++) frame[i] = SENTINEL;
    screen_width = w;
    screen_height = h;
    pitch = stride * sizeof(*frame);
    base = (uint8_t *)frame;
    red_first = rgb;
    fbcon_init();
    g_fb_ready = false;
    panic_screen(&report);
    assert(frame[0] == SENTINEL);
    g_fb_ready = true;
    fbcon_set_cursor_visible(true);
    panic_screen(&report);
    fbcon_set_cursor_visible(false);
    unsigned accent = 0, white = 0;
    for (unsigned y = 0; y < h; y++) {
        for (unsigned x = 0; x < stride; x++) {
            uint32_t pixel = frame[y * stride + x];
            assert((pixel == SENTINEL) == (x >= w));
            accent += pixel == native_color(0xff926e);
            white += pixel == native_color(0xf2f6fc);
        }
    }
    assert(accent && white);
    free(frame);
    base = (uint8_t *)pixels;
    pitch = sizeof(pixels[0]);
}

static void query(void *owner, unsigned row, unsigned col) {
    int *calls = owner;
    if (!*calls) assert(row == 0 && col == 0);
    else assert(row == 2 && col == 3);
    (*calls)++;
}

static void test_shell_controls(bool rgb) {
    /* Four columns. Reproduce zsh's full-width padding, fish's probes,
     * redraws and out-of-band metadata, even across single-byte writes. */
    const char stream[] =
        "\033[1m\033[7m%\033[27m\033[m\017   \r \r\033[J"
        "\033[?2004hA\033[32mB\033[mCD\r\033[2C\033[K\n"
        "\033]7;file://akaos/home/user\007\033P+q696e646e\033\\\033[0c"
        "\033]133;A\033\\\033[>4;1mX\bY\342\217\216\033[6n"
        "\033[9999999999999C\033[1D!\033[?2004l";
    reset(rgb);
    fbcon_putc('A');
    fbcon_set_color(COLOR_GREEN, COLOR_BLACK);
    fbcon_putc('B');
    fbcon_reset_color();
    fbcon_puts("\nY?!");
    memcpy(snapshot, pixels, sizeof(snapshot));
    for (int split = 0; split <= 1; split++) {
        reset(rgb);
        int calls = 0;
        if (split) {
            for (unsigned i = 0; i < sizeof(stream)-1; i++)
                fbcon_terminal(stream+i, 1, query, &calls);
        } else fbcon_terminal(stream, sizeof(stream)-1, query, &calls);
        assert(calls == 2);
        assert(!memcmp(snapshot, pixels, sizeof(snapshot)));
        fbcon_set_cursor_visible(true);
        expect_cursor(3, 1, 0xffffff);
        fbcon_terminal("\033[?25l", 6, NULL, NULL);
        assert(!memcmp(snapshot, pixels, sizeof(snapshot)));
        fbcon_terminal("\033[?25h", 6, NULL, NULL);
        expect_cursor(3, 1, 0xffffff);
    }
}

int main(void) {
    test_shell_controls(false);
    test_shell_controls(true);
    test_cursor_preserves_glyphs(false);
    test_cursor_preserves_glyphs(true);
    test_edit_and_wrap();
    test_clear_and_scroll(false);
    test_clear_and_scroll(true);
    test_batch_matches_character_writes(false);
    test_batch_matches_character_writes(true);
    test_many_colored_scrolls(false);
    test_many_colored_scrolls(true);
    test_graphics_invalidation(false);
    test_graphics_invalidation(true);
    test_large_batch_renders_only_final_screen(false);
    test_large_batch_renders_only_final_screen(true);
    test_small_or_absent_framebuffer();
    test_panic_screen(160, 100, false);
    test_panic_screen(320, 240, true);
    test_panic_screen(800, 600, false);
    test_panic_screen(1283, 801, true);
    puts("Framebuffer console cursor, scrolling and panic screen tests passed");
    return 0;
}

/* Last-resort graphics. Draw directly into the boot framebuffer using only
 * the built-in font, with no heap, interrupts, desktop or device queues. */
#include "panic.h"
#include "fb.h"
#include "fbcon.h"

#define INK     0x0c1421
#define PANEL   0x172438
#define RULE    0x2d4057
#define WHITE   0xf2f6fc
#define MUTED   0xa4b8ce
#define ACCENT  0xff926e

static unsigned smaller(unsigned a, unsigned b) { return a < b ? a : b; }

/* All coordinates are pixels. Honor both GOP byte orders and row padding. */
static void box(unsigned x, unsigned y, unsigned w, unsigned h, uint32_t color) {
    if (x >= fb_get_width() || y >= fb_get_height()) return;
    w = smaller(w, fb_get_width() - x);
    h = smaller(h, fb_get_height() - y);
    color = fb_native_color(color);
    for (unsigned j = 0; j < h; j++) {
        volatile uint32_t *row = (volatile uint32_t *)(fb_get_base() + (y + j) * fb_get_pitch());
        for (unsigned i = 0; i < w; i++) row[x + i] = color;
    }
}

static void text(unsigned x, unsigned y, unsigned scale, uint32_t color, const char *s,
                 unsigned limit) {
    for (unsigned i = 0; i < limit && s[i]; i++, x += 8 * scale) {
        unsigned char c = s[i];
        const uint8_t *glyph = g_font[(c >= ' ' && c <= '~' ? c : '?') - ' '];
        for (unsigned j = 0; j < 8; j++)
            for (unsigned k = 0; k < 8; k++)
                if (glyph[j] & (0x80 >> k)) box(x + k * scale, y + j * scale, scale, scale, color);
    }
}

/* Pixel monitor with crossed eyes. */
static void monitor(unsigned x, unsigned y, unsigned s) {
    box(x + 2*s, y, 22*s, 20*s, ACCENT);
    box(x, y + 2*s, 26*s, 16*s, ACCENT);
    box(x + 2*s, y + 2*s, 22*s, 14*s, INK);
    for (unsigned i = 0; i < 2; i++) {
        unsigned eye = x + (6 + i * 9) * s;
        for (unsigned j = 0; j < 5; j++) {
            box(eye + j*s, y + (4+j)*s, s, s, ACCENT);
            box(eye + (4-j)*s, y + (4+j)*s, s, s, ACCENT);
        }
    }
    box(x + 10*s, y + 11*s, 6*s, s, ACCENT);
    box(x + 9*s, y + 12*s, s, s, ACCENT);
    box(x + 16*s, y + 12*s, s, s, ACCENT);
    box(x + 19*s, y + 17*s, 3*s, s, INK);
    box(x + 10*s, y + 20*s, 6*s, 2*s, ACCENT);
    box(x + 6*s, y + 22*s, 14*s, 2*s, ACCENT);
}

static unsigned length(const char *p, unsigned limit) {
    unsigned n = 0;
    while (n < limit && p[n]) n++;
    return n;
}

void panic_screen(const struct panic_report *report) {
    if (!g_fb_ready) return;
    unsigned w = fb_get_width(), h = fb_get_height();
    if (!fb_get_base() || !w || !h || w > fb_get_pitch() / 4 || fb_get_pitch() > UINT32_MAX / h)
        return;
    fbcon_invalidate();
    box(0, 0, w, h, INK);
    if (w < 320 || h < 240) {
        text(0, 0, 1, ACCENT, "Kernel panic", w / 8);
        text(0, 12, 1, WHITE, report->reason, w / 8);
        return;
    }

    /* The body uses whole 8x8 cells, centered with room for four fields.
     * Reserve one row per field before wrapping a long path. */
    unsigned s = smaller(w / 400, h / 288);
    if (!s) s = 1;
    unsigned cell = 8 * s, cols = smaller(60, (w - w / 8) / cell);
    unsigned width = cols * cell, left = (w - width) / 2, right = left + width;
    unsigned values = cols - 15, fields = 0, rows = 0, lines[PANIC_MAX_FIELDS];
    while (fields < PANIC_MAX_FIELDS && report->fields[fields].label) fields++;
    enum { FIXED_HEIGHT = 150, PANEL_PADDING = 12, ROW_HEIGHT = 18, MARGIN = 3 };
    unsigned max_rows = (h / s - FIXED_HEIGHT - PANEL_PADDING - 2 * MARGIN) / ROW_HEIGHT;
    unsigned spare = max_rows - fields;
    for (unsigned i = 0; i < fields; i++) {
        unsigned n = length(report->fields[i].value, (spare + 1) * values);
        unsigned extra = n ? (n - 1) / values : 0;
        lines[i] = 1 + extra;
        rows += lines[i];
        spare -= extra;
    }
    unsigned panel = (rows ? rows * ROW_HEIGHT + PANEL_PADDING : 1) * s;
    unsigned top = (h - (FIXED_HEIGHT * s + panel)) / 2;
    const char *arch = sizeof(uintptr_t) == 8 ? "x86_64" : "i386";
    text(left, top, s, WHITE, "AkaOS", 5);
    box(left + 7 * cell, top - s, s, 9 * s, RULE);
    text(left + 9 * cell, top, s, MUTED, arch, 6);
    box(right - 15 * cell, top + s, 5*s, 5*s, ACCENT);
    text(right - 13 * cell, top, s, ACCENT, "SYSTEM HALTED", 13);
    box(left, top + 20*s, width, s, RULE);

    unsigned headline = smaller(3*s, (width - 64*s) / (12 * 8));
    text(left, top + 42*s, headline, WHITE, "Kernel panic", 12);
    monitor(right - 52*s, top + 40*s, 2*s);
    unsigned reason = (3*s + 1) / 2;
    unsigned available = width - 60*s;
    unsigned n = length(report->reason, 96);
    if (n * 8 * reason > available) reason = s;
    unsigned wrap = available / (8 * reason);
    text(left, top + 76*s, reason, ACCENT, report->reason, wrap);
    if (n > wrap) text(left, top + 88*s, reason, ACCENT, report->reason + wrap, wrap);

    unsigned y = top + 110*s;
    box(left, y, width, panel, rows ? PANEL : RULE);
    unsigned line = y + 11*s;
    for (unsigned i = 0; i < fields; i++) {
        const char *value = report->fields[i].value;
        text(left + 2*cell, line, s, MUTED, report->fields[i].label, 10);
        for (unsigned j = 0; j < lines[i]; j++, line += ROW_HEIGHT*s) {
            bool cut = j + 1 == lines[i] && length(value, values + 1) > values;
            text(left + 13*cell, line, s, WHITE, value, cut ? values - 3 : values);
            if (cut) text(right - 5*cell, line, s, MUTED, "...", 3);
            if (j + 1 < lines[i]) value += values;
        }
    }
    y += panel + 18*s;
    text(left, y, s, WHITE, "Note this error before restarting.", cols);
    text(left, y + 15*s, s, MUTED, "Serial log on COM1 at 115200 baud.", cols);
}

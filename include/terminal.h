#ifndef AKAOS_TERMINAL_H
#define AKAOS_TERMINAL_H

#include <stdbool.h>
#include <stdint.h>

/* Streaming subset of TERM=linux used by shell line editors. Cells use the
 * framebuffer's ASCII + VGA foreground/background representation. */
struct terminal {
    int x, y, cols, rows;
    unsigned fg, bg;
    bool bold, reverse, wrap, hidden;
    enum { VT_TEXT, VT_ESC, VT_CHARSET, VT_CSI, VT_STRING, VT_STRING_ESC } state;
    unsigned param[16], last, prefix, continuations;
    void (*draw)(int x, int y, uint16_t cell);
    void (*scroll)(void);
    void (*reply)(void *owner, unsigned row, unsigned col);
    void *owner;
};

static inline uint16_t vt_cell(struct terminal *t, unsigned c) {
    unsigned fg = t->fg | (t->bold ? 8 : 0);
    return c | (t->reverse ? (t->bg << 8) | (fg << 12) : (fg << 8) | (t->bg << 12));
}

static inline void vt_sgr(struct terminal *t) {
    static const unsigned vga[] = {0, 4, 2, 6, 1, 5, 3, 7};
    for (unsigned i = 0; i <= t->last; i++) {
        unsigned p = t->param[i];
        if (!p) {
            t->fg = 15;
            t->bg = 0;
            t->bold = t->reverse = false;
        } else if (p == 1 || p == 22) t->bold = p == 1;
        else if (p == 7 || p == 27) t->reverse = p == 7;
        else if (p == 39) t->fg = 15;
        else if (p == 49) t->bg = 0;
        else if (p >= 30 && p <= 37) t->fg = vga[p - 30];
        else if (p >= 40 && p <= 47) t->bg = vga[p - 40];
        else if (p >= 90 && p <= 97) t->fg = 8 + vga[p - 90];
        else if (p >= 100 && p <= 107) t->bg = 8 + vga[p - 100];
        else if ((p == 38 || p == 48) && i < t->last) {
            /* Skip extended color operands as a unit. */
            unsigned mode = t->param[++i];
            i += mode == 2 ? 3 : mode == 5 ? 1 : 0;
        }
    }
}

static inline int vt_limit(int pos, int size) {
    return pos < 0 ? 0 : pos >= size ? size - 1 : pos;
}

static inline void vt_csi(struct terminal *t, unsigned c) {
    unsigned p = t->param[0];
    int n = p ? (int)p : 1;
    if (t->prefix) {
        if (t->prefix == '?' && p == 25 && (c == 'l' || c == 'h')) t->hidden = c == 'l';
        return;
    }
    switch (c) {
    case 'm': vt_sgr(t); return;
    case 'c': /* Primary device attributes */
        if (!p && t->reply) t->reply(t->owner, 0, 0);
        return;
    case 'n':
        if (p == 6 && t->reply) t->reply(t->owner, t->y + 1, t->x + 1);
        return;
    case 'A': t->y -= n; break;
    case 'B': t->y += n; break;
    case 'C': t->x += n; break;
    case 'D': t->x -= n; break;
    case 'G': t->x = n - 1; break;
    case 'H': case 'f':
        t->y = n - 1;
        t->x = t->last && t->param[1] ? (int)t->param[1] - 1 : 0;
        break;
    case 'J': case 'K': case 'X': {
        int pos = t->y * t->cols + t->x;
        int first = c == 'J' ? 0 : pos - t->x;
        int end = c == 'J' ? t->rows * t->cols : first + t->cols;
        if (c == 'X') {
            first = pos;
            if (pos + n < end) end = pos + n;
        } else if (!p) first = pos;
        else if (p == 1) end = pos + 1;
        else if (p != 2) return;
        for (int i = first; i < end; i++) t->draw(i % t->cols, i / t->cols, vt_cell(t, ' '));
        break;
    }
    default: return;
    }
    t->wrap = false;
    t->x = vt_limit(t->x, t->cols);
    t->y = vt_limit(t->y, t->rows);
}

static inline void vt_newline(struct terminal *t) {
    t->x = 0;
    if (++t->y == t->rows) {
        t->scroll();
        t->y--;
    }
}

static inline void vt_byte(struct terminal *t, uint8_t c) {
    /* OSC titles and DCS probes can span writes. BEL and ST terminate them. */
    if (t->state == VT_STRING || t->state == VT_STRING_ESC) {
        if (c == 7 || (t->state == VT_STRING_ESC && c == '\\')) t->state = VT_TEXT;
        else if (c == '\033') t->state = VT_STRING_ESC;
        else if (c < 32) t->state = VT_TEXT;
        else t->state = VT_STRING;
        if (t->state != VT_TEXT || c >= 32 || c == 7) return;
    }
    if (t->continuations && (c & 0xc0) == 0x80) {
        t->continuations--;
        return;
    }
    t->continuations = 0;
    if (c == '\033') { t->state = VT_ESC; return; }
    if (c < 32) {
        t->state = VT_TEXT;
        if (c == '\r') t->x = 0;
        else if (c == '\n') vt_newline(t);
        else if (c == '\b') { if (t->x) t->x--; }
        else if (c == '\t') t->x = vt_limit((t->x + 8) & ~7, t->cols);
        else return;
        t->wrap = false;
        return;
    }
    if (t->state == VT_ESC) {
        t->state = VT_TEXT;
        if (c == '[') {
            t->state = VT_CSI;
            t->prefix = t->last = t->param[0] = 0;
        } else if (c == ']' || c == 'P' || c == '^' || c == '_') t->state = VT_STRING;
        else if (c == '(' || c == ')') t->state = VT_CHARSET;
        return;
    }
    if (t->state == VT_CHARSET) { t->state = VT_TEXT; return; }
    if (t->state == VT_CSI) {
        if (c >= '0' && c <= '9') {
            unsigned *p = &t->param[t->last];
            if (*p < 10000) *p = *p * 10 + c - '0';
        } else if (c == ';' && t->last < 15) t->param[++t->last] = 0;
        else if (c < 0x40) t->prefix = c;
        else {
            t->state = VT_TEXT;
            vt_csi(t, c);
        }
        return;
    }
    if (c == 127) return;
    if (c >= 128) {
        /* The 8x8 font has ASCII only. Use one fallback per UTF-8 character. */
        if (c >= 0xc2 && c <= 0xf4) t->continuations = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        c = '?';
    }
    /* Last-column padding followed by CR must not advance to a new row. */
    if (t->wrap) vt_newline(t);
    t->draw(t->x, t->y, vt_cell(t, c));
    t->wrap = t->x == t->cols - 1;
    if (!t->wrap) t->x++;
}
#endif

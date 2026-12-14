#ifndef DESKTOP_DRAW_H
#define DESKTOP_DRAW_H

#include <syscall.h>
#include <string.h>

static struct wm_info screen;
static uint32_t pixels[65536];
static int left, top, right, bottom;

static int clamp(int value, int low, int high) {
    return value < low ? low : value > high ? high : value;
}

static void fill(int xpos, int ypos, int width, int height, uint32_t color) {
    int end = xpos + width, base = ypos + height;
    if (xpos < left) xpos = left;
    if (ypos < top) ypos = top;
    if (end > right) end = right;
    if (base > bottom) base = bottom;
    if (xpos >= end || ypos >= base) return;
    for (int row = ypos; row < base; row++) {
        uint32_t *dest = pixels + (row - top) * (right - left) + xpos - left;
        for (int col = xpos; col < end; col++) *dest++ = color;
    }
}

static void panel(int xpos, int ypos, int width, int height, uint32_t color) {
    fill(xpos + 4, ypos, width - 8, height, color);
    fill(xpos + 2, ypos + 1, width - 4, height - 2, color);
    fill(xpos, ypos + 4, width, height - 8, color);
}

static void text(int xpos, int ypos, const char *str, int scale, uint32_t color) {
    if (ypos >= bottom || ypos + scale * 8 <= top) return;
    for (; *str && xpos < right; str++, xpos += 8 * scale) {
        if (xpos + 8 * scale <= left) continue;
        unsigned glyph = *str >= 32 && *str <= 126 ? *str - 32 : '?' - 32;
        for (int row = 0; row < 8; row++) {
            int bits = screen.font[glyph][row];
            for (int col = 0; col < 8; col++)
                if (bits & (128 >> col)) fill(xpos + col * scale, ypos + row * scale, scale, scale, color);
        }
    }
}

static void center(int xpos, int ypos, const char *str, int scale, uint32_t color) {
    text(xpos - strlen(str) * 4 * scale, ypos, str, scale, color);
}

static uint32_t blend(uint32_t start, uint32_t end, int amount) {
    unsigned weight = clamp(amount, 0, 256);
    unsigned outer = (start & 0xff00ff) * (256 - weight) + (end & 0xff00ff) * weight;
    unsigned middle = (start & 0xff00) * (256 - weight) + (end & 0xff00) * weight;
    return ((outer >> 8) & 0xff00ff) | ((middle >> 8) & 0xff00);
}

static unsigned noise(unsigned seed) {
    seed = (seed ^ (seed >> 16)) * 0x45d9f3bu;
    return seed ^ (seed >> 16);
}

static void wallpaper(void) {
    static const int ridges[][17] = {
        {47, 42, 50, 44, 51, 46, 51, 54, 45, 50, 40, 48, 54, 51, 43, 46, 37},
        {54, 52, 45, 50, 53, 59, 54, 55, 58, 53, 50, 57, 60, 56, 50, 53, 48},
        {46, 53, 58, 55, 62, 61, 63, 59, 60, 63, 61, 64, 65, 63, 60, 56, 51}
    };
    static const uint32_t shades[] = {0xab749f, 0x735d96, 0x444679};
    int width = screen.width, height = screen.height;
    int sun = width * 3 / 4, radius = height / 9, lake = height * 66 / 100;
    for (int row = top; row < bottom; row++) {
        int level = row * 256 / height;
        uint32_t sky = level < 68 ? blend(0x242856, 0x9363af, level * 256 / 68) :
                       level < 120 ? blend(0x9363af, 0xff9784, (level - 68) * 256 / 52) :
                       blend(0xff9784, 0xffce91, (level - 120) * 6);
        if (row >= lake) sky = blend(0xcb819e, 0x343764, (row - lake) * 256 / (height - lake));
        fill(left, row, right - left, 1, sky);
        int delta = row - height * 39 / 100;
        if (delta >= -radius && delta <= radius && (delta < 0 || delta % 15 > delta / 17)) {
            int span = radius;
            while (span * span + delta * delta > radius * radius) span--;
            fill(sun - span, row, span * 2, 1, blend(0xfff5ca, 0xffb678, 128 + delta * 128 / radius));
        }
        if (row >= lake && row % 5 < 2) {
            unsigned ripple = noise(row / 5);
            int span = 10 + ripple % radius;
            fill(sun - span + (int)(ripple % 71) - 35, row, span * 2, 1,
                 blend(0xffdc9e, sky, (row - lake) * 310 / (height - lake)));
        }
    }
    for (unsigned star = 1; star < 105; star++) {
        int xpos = noise(star) % width, ypos = noise(star + 300) % (height / 3);
        fill(xpos, ypos, 2, 2, 0xffdfd3);
        if (star % 11 == 0) {
            fill(xpos - 3, ypos, 8, 2, 0xffdfd3);
            fill(xpos, ypos - 3, 2, 8, 0xffdfd3);
        }
    }
    if (bottom < height / 3) return;
    for (int xpos = left & ~3; xpos < right; xpos += 4) {
        int step = xpos * 16 / width, offset = xpos * 16 % width;
        if (top < lake) {
            for (int layer = 0; layer < 3; layer++) {
                const int *ridge = ridges[layer] + step;
                int peak = (ridge[0] * (width - offset) + ridge[1] * offset) * height / (width * 100);
                peak += (int)(noise(xpos / 12 + layer) % 6) - 3;
                fill(xpos, peak, 4, lake - peak, shades[layer]);
            }
        }
        int distance = xpos < width / 2 ? xpos : width - xpos;
        int bank = height * 71 / 100 + distance / 2 + noise(xpos / 20) % 8;
        fill(xpos, bank, 4, height - bank, 0x24294e);
        if (xpos % 24 == 0 && bank < height) {
            int size = 12 + noise(xpos) % (height / 8);
            for (int branch = 0; branch < size; branch += 4) {
                int spread = branch / 7 + branch % 24 / 3;
                fill(xpos - spread, bank - size + branch, spread * 2 + 3, 5, 0x24294e);
            }
        }
    }
}

#endif

#include "fb.h"
#include "debug.h"
#include "io.h"
#include "memory.h"
#include "fbcon.h"
#include <stdint.h>

#define VBE_DISPI_INDEX_PORT 0x01CE
#define VBE_DISPI_DATA_PORT  0x01CF

#define VBE_DISPI_INDEX_XRES    1
#define VBE_DISPI_INDEX_YRES    2
#define VBE_DISPI_INDEX_BPP     3
#define VBE_DISPI_INDEX_ENABLE  4

#define VBE_DISPI_DISABLED      0x00
#define VBE_DISPI_ENABLED       0x01
#define VBE_DISPI_LFB_ENABLED   0x40
#define VBE_DISPI_NOCLEARMEM    0x80

#define PCI_CONFIG_ADDRESS 0xCF8
#define PCI_CONFIG_DATA    0xCFC

bool g_fb_ready = false;

static uint8_t *g_fb;
static uint32_t g_width;
static uint32_t g_height;
static uint32_t g_pitch;
static uint8_t g_bpp;
static bool g_red_first;

void fb_set_rgb_order(bool red_first) {
    g_red_first = red_first;
}

static void serial_put_hex32(uint32_t v)
{
    char hex[] = "0123456789ABCDEF";
    for (int i = 28; i >= 0; i -= 4) {
        serial_putc(hex[(v >> i) & 0xF]);
    }
}

static void serial_put_dec(uint32_t v)
{
    char buf[11];
    int i = 10;
    buf[i] = '\0';
    if (v == 0) { buf[--i] = '0'; }
    while (v > 0 && i >= 0) {
        buf[--i] = '0' + (v % 10);
        v /= 10;
    }
    serial_puts(&buf[i]);
}

static void bochs_vbe_write(uint16_t index, uint16_t value) {
    outw(VBE_DISPI_INDEX_PORT, index);
    outw(VBE_DISPI_DATA_PORT, value);
}

static uint32_t pci_read_config(uint8_t bus, uint8_t dev, uint8_t func, uint8_t offset) {
    uint32_t address = (1u << 31) | ((uint32_t)bus << 16) |
        ((uint32_t)dev << 11) | ((uint32_t)func << 8) | (offset & 0xFC);
    outl(PCI_CONFIG_ADDRESS, address);
    return inl(PCI_CONFIG_DATA);
}

void fb_init(uint64_t addr, uint32_t width, uint32_t height,
    uint32_t pitch, uint8_t bpp)
{
    if (sizeof(uintptr_t) == 4 && addr >> 32) {
        serial_puts("[fb] WARNING: framebuffer addr > 4GB, truncating to 32-bit\n");
    }

    g_fb = (uint8_t *)(uintptr_t)addr;
    g_width = width;
    g_height = height;
    g_pitch = pitch;
    g_bpp = bpp;

    serial_puts("[fb] init: addr=0x");
    serial_put_hex32((uint32_t)addr);
    serial_puts(" width=");
    serial_put_dec(width);
    serial_puts(" height=");
    serial_put_dec(height);
    serial_puts(" pitch=");
    serial_put_dec(pitch);
    serial_puts(" bpp=");
    serial_put_dec(bpp);
    serial_puts("\n");

    g_fb_ready = true;

    fb_clear(0x00101010);
}

int bochs_vbe_init_fb(void) {
    uint32_t lfb_addr = 0;
    int found = 0;
    for (int bus = 0; bus < 1 && !found; bus++) {
        for (int dev = 0; dev < 32 && !found; dev++) {
            uint32_t vendor_device = pci_read_config(bus, dev, 0, 0);
            uint16_t vendor = vendor_device & 0xFFFF;
            uint16_t device = (vendor_device >> 16) & 0xFFFF;
            if (vendor == 0x1234 && device == 0x1111) {
                serial_puts("[fb] found Bochs VBE device via PCI\n");
                /* 扫描 6 个 BAR，取第一个 memory-mapped BAR */
                for (int bar = 0; bar < 6; bar++) {
                    uint32_t addr = pci_read_config(bus, dev, 0, 0x10 + bar * 4);
                    if (!(addr & 0x1)) {           /* bit0=0 => memory BAR */
                        lfb_addr = addr & 0xFFFFFFF0;
                        serial_puts("[fb] LFB at BAR");
                        serial_put_dec(bar);
                        serial_puts(": 0x");
                        serial_put_hex32(lfb_addr);
                        serial_puts("\n");
                        break;
                    }
                }
                found = 1;
            }
        }
    }

    if (!found) {
        /* Real GPUs do not implement the emulator's DISPI ports. */
        serial_puts("[fb] Bochs VBE device not found\n");
        return -1;
    }

    if (lfb_addr == 0) {
        serial_puts("[fb] WARNING: LFB address is NULL\n");
        return -1;
    }

    bochs_vbe_write(VBE_DISPI_INDEX_ENABLE, VBE_DISPI_DISABLED);
    bochs_vbe_write(VBE_DISPI_INDEX_XRES, 1024);
    bochs_vbe_write(VBE_DISPI_INDEX_YRES, 768);
    bochs_vbe_write(VBE_DISPI_INDEX_BPP, 32);
    bochs_vbe_write(VBE_DISPI_INDEX_ENABLE, VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED | VBE_DISPI_NOCLEARMEM);

    uint32_t fb_size = 1024 * 768 * 4;
    uint32_t fb_start = lfb_addr & 0xFFFFF000;
    uint32_t fb_end = (lfb_addr + fb_size + 0xFFF) & 0xFFFFF000;
    serial_puts("[fb] mapping framebuffer physical pages (PCD|PWT)\n");
    for (uint32_t vaddr = fb_start; vaddr < fb_end; vaddr += 0x1000) {
        page_map(kernel_pd, vaddr, vaddr, PAGE_WRITE | PAGE_PWT | PAGE_PCD);
    }
    paging_switch_directory(kernel_pd);

    fb_set_rgb_order(false);
    fb_init(lfb_addr, 1024, 768, 1024 * 4, 32);
    return 0;
}

/* 颜色条测试：横向 RGB 渐变，可验证 pitch/bpp/endian/地址 */
void fb_draw_color_bars(void) {
    if (!g_fb_ready) return;
    for (uint32_t y = 0; y < g_height; y++) {
        for (uint32_t x = 0; x < g_width; x++) {
            uint32_t color = (x << 16) | (y << 8) | ((x + y) & 0xFF);
            fb_putpixel(x, y, color);
        }
    }
}

bool fb_is_ready(void) {
    return g_fb_ready;
}

uint32_t fb_get_width(void)  { return g_width; }
uint32_t fb_get_height(void) { return g_height; }
uint32_t fb_get_pitch(void)  { return g_pitch; }
uint8_t *fb_get_base(void)   { return g_fb; }

void fb_clear(uint32_t color)
{
    if (!g_fb_ready) return;
    fbcon_invalidate();
    color = fb_native_color(color);
    for (uint32_t y = 0; y < g_height; y++) {
        volatile uint32_t *row = (volatile uint32_t *)(g_fb + y * g_pitch);
        for (uint32_t x = 0; x < g_width; x++) row[x] = color;
    }
}

uint32_t fb_native_color(uint32_t color) {
    if (g_red_first)
        color = (color & 0xFF00FF00u) | ((color & 0xFFu) << 16) |
                ((color >> 16) & 0xFFu);
    return color;
}

void fb_putpixel(int x, int y, uint32_t color)
{
    if (!g_fb_ready) return;
    if (x < 0 || y < 0) return;
    if ((uint32_t)x >= g_width || (uint32_t)y >= g_height) return;

    fbcon_invalidate();
    volatile uint32_t *pixel = (volatile uint32_t *)(g_fb + y * g_pitch + x * 4);
    *pixel = fb_native_color(color);
}

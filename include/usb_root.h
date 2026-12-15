#ifndef USB_ROOT_H
#define USB_ROOT_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#ifdef __KERNEL__
#include <memory.h>
#endif

/* Locate the labelled ext2 volume on a 512-byte-sector USB BOT disk.
 * The transport exposes only this range to the filesystem after selection. */
struct usb_root_range { uint32_t first, count; };
typedef bool (*usb_root_reader)(uint32_t lba, void *data, uint32_t count);

static inline uint32_t usb_root_u32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline uint64_t usb_root_u64(const uint8_t *p) {
    return usb_root_u32(p) | (uint64_t)usb_root_u32(p + 4) << 32;
}
static inline uint32_t usb_root_crc(uint32_t crc, const uint8_t *data, uint32_t size) {
    while (size--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
    }
    return crc;
}
static bool usb_root_ext2(usb_root_reader read, uint32_t last, uint32_t first, uint32_t count) {
    uint8_t sb[512];
    if (count < 4 || first > last || count - 1 > last - first || !read(first + 2, sb, 1)) return false;
    uint32_t blocks = usb_root_u32(sb + 4);
    return usb_root_u32(sb + 56) == 0x0001ef53 && !usb_root_u32(sb + 24) &&
           blocks >= 4 && blocks <= count / 2 &&
           (!memcmp(sb + 120, "AKAOS", 6) || !memcmp(sb + 120, "ANTIGRAVITY", 12));
}
static bool usb_root_gpt(usb_root_reader read, uint32_t last, struct usb_root_range *range) {
    /* GPT Linux filesystem data partition, in on-disk GUID byte order. */
    static const uint8_t linux_fs[16] = {0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47,
                                         0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4};
    uint8_t data[512];
    if (!read(1, data, 1) || memcmp(data, "EFI PART", 8) || usb_root_u32(data + 8) != 0x10000) return false;
    uint32_t bytes = usb_root_u32(data + 12), header_crc = usb_root_u32(data + 16);
    if (bytes < 92 || bytes > sizeof(data)) return false;
    memset(data + 16, 0, 4);
    if (~usb_root_crc(UINT32_MAX, data, bytes) != header_crc || usb_root_u64(data + 24) != 1) return false;
    uint64_t backup = usb_root_u64(data + 32), first = usb_root_u64(data + 40);
    uint64_t end = usb_root_u64(data + 48), table = usb_root_u64(data + 72);
    uint32_t entries = usb_root_u32(data + 80), entry_size = usb_root_u32(data + 84);
    uint32_t table_crc = usb_root_u32(data + 88);
    /* Bound boot-time work and support the standard 128-byte GPT entries. */
    if (!entries || entries > 128 || entry_size != 128 || table < 2 || first > end ||
        end >= backup || backup > last || table >= first ||
        (entries + 3) / 4 > first - table || (entries + 3) / 4 >= backup - end) return false;
    uint32_t crc = UINT32_MAX;
    for (uint32_t offset = 0; offset < entries * 128; offset += 512) {
        if (!read((uint32_t)table + offset / 512, data, 1)) return false;
        uint32_t used = entries * 128 - offset;
        crc = usb_root_crc(crc, data, used < 512 ? used : 512);
    }
    if (~crc != table_crc) return false;
    for (uint32_t index = 0; index < entries; index++) {
        if (!(index % 4) && !read((uint32_t)table + index / 4, data, 1)) return false;
        const uint8_t *entry = data + (index % 4) * 128;
        if (memcmp(entry, linux_fs, sizeof(linux_fs))) continue;
        uint64_t start = usb_root_u64(entry + 32), finish = usb_root_u64(entry + 40);
        if (start < first || finish > end || start > finish) continue;
        uint32_t count = (uint32_t)(finish - start + 1);
        if (usb_root_ext2(read, last, (uint32_t)start, count)) {
            *range = (struct usb_root_range){(uint32_t)start, count};
            return true;
        }
    }
    return false;
}
static bool usb_root_find(usb_root_reader read, uint32_t last, struct usb_root_range *range) {
    uint8_t data[512];
    if (last < 3 || last == UINT32_MAX || !read(0, data, 1)) return false;
    if (data[510] != 0x55 || data[511] != 0xaa) {
        if (!usb_root_ext2(read, last, 0, last + 1)) return false;
        *range = (struct usb_root_range){0, last + 1};
        return true;
    }
    /* Never treat a damaged GPT as a raw filesystem or a hybrid MBR. */
    for (unsigned i = 0; i < 4; i++)
        if (data[446 + i * 16 + 4] == 0xee) return usb_root_gpt(read, last, range);
    for (unsigned i = 0; i < 4; i++) {
        const uint8_t *entry = data + 446 + i * 16;
        uint32_t first = usb_root_u32(entry + 8), count = usb_root_u32(entry + 12);
        if (entry[4] == 0x83 && first && usb_root_ext2(read, last, first, count)) {
            *range = (struct usb_root_range){first, count};
            return true;
        }
    }
    return false;
}
#endif

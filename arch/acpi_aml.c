#include "acpi.h"

static bool aml_integer(const uint8_t **cursor, const uint8_t *end, uint64_t *value)
{
    if (*cursor >= end) return false;
    uint8_t opcode = *(*cursor)++;
    unsigned bytes;
    switch (opcode) {
    case 0x00: *value = 0; return true;
    case 0x01: *value = 1; return true;
    case 0xFF: *value = UINT64_MAX; return true;
    case 0x0A: bytes = 1; break;
    case 0x0B: bytes = 2; break;
    case 0x0C: bytes = 4; break;
    case 0x0E: bytes = 8; break;
    default: return false;
    }
    if ((size_t)(end - *cursor) < bytes) return false;
    *value = 0;
    for (unsigned i = 0; i < bytes; i++)
        *value |= (uint64_t)(*cursor)[i] << (i * 8);
    *cursor += bytes;
    return true;
}

bool acpi_aml_s5(const uint8_t *aml, size_t length, uint8_t *type_a, uint8_t *type_b)
{
    if (!aml || !type_a || !type_b || length < 9) return false;
    const uint8_t *end = aml + length;
    for (const uint8_t *p = aml; p <= end - 7; p++) {
        if (p[0] != 0x08 || p[1] != '_' || p[2] != 'S' || p[3] != '5' ||
            p[4] != '_' || p[5] != 0x12) continue;

        const uint8_t *package = p + 5;
        uint8_t lead = package[1];
        unsigned follow = lead >> 6;
        unsigned length_bytes = follow + 1;
        if ((size_t)(end - package - 1) < length_bytes) continue;
        uint32_t package_length = lead & (follow ? 0x0Fu : 0x3Fu);
        for (unsigned i = 0; i < follow; i++)
            package_length |= (uint32_t)package[2 + i] << (4 + i * 8);
        uint64_t package_end_offset = (uint64_t)(package - aml) + 1 + package_length;
        if (package_length < length_bytes + 3 || package_end_offset > length) continue;

        const uint8_t *cursor = package + 1 + length_bytes;
        const uint8_t *package_end = aml + package_end_offset;
        if (cursor >= package_end || *cursor++ < 2) continue;
        uint64_t a, b;
        if (!aml_integer(&cursor, package_end, &a) ||
            !aml_integer(&cursor, package_end, &b) || a > 7 || b > 7) continue;
        *type_a = (uint8_t)a;
        *type_b = (uint8_t)b;
        return true;
    }
    return false;
}

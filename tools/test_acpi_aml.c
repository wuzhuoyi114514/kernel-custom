#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "acpi.h"

static void valid_package(const uint8_t *aml, size_t length, uint8_t a, uint8_t b)
{
    uint8_t type_a = 0xAA, type_b = 0xBB;
    assert(acpi_aml_s5(aml, length, &type_a, &type_b));
    assert(type_a == a && type_b == b);
}

static void invalid_package(const uint8_t *aml, size_t length)
{
    uint8_t type_a = 0xAA, type_b = 0xBB;
    assert(!acpi_aml_s5(aml, length, &type_a, &type_b));
    assert(type_a == 0xAA && type_b == 0xBB);
}

int main(void)
{
    static const uint8_t qemu_zero[] = {
        0x08, '_', 'S', '5', '_', 0x12, 0x06, 0x04, 0, 0, 0, 0
    };
    static const uint8_t nonzero_bytes[] = {
        0x08, '_', 'S', '5', '_', 0x12, 0x08, 0x04, 0x0A, 5, 0x0A, 6, 0, 0
    };
    static const uint8_t nonzero_words[] = {
        0x08, '_', 'S', '5', '_', 0x12, 0x0A, 0x04,
        0x0B, 0x03, 0, 0x0B, 0x04, 0, 0, 0
    };
    static const uint8_t malformed_length[] = {
        0x08, '_', 'S', '5', '_', 0x12, 0x3F, 0x02, 0, 0
    };
    static const uint8_t invalid_type[] = {
        0x08, '_', 'S', '5', '_', 0x12, 0x08, 0x04, 0x0A, 8, 0x0A, 1, 0, 0
    };
    static const uint8_t wrong_name[] = {
        0x08, '_', 'S', '4', '_', 0x12, 0x06, 0x04, 0, 0, 0, 0
    };

    valid_package(qemu_zero, sizeof(qemu_zero), 0, 0);
    valid_package(nonzero_bytes, sizeof(nonzero_bytes), 5, 6);
    valid_package(nonzero_words, sizeof(nonzero_words), 3, 4);
    invalid_package(malformed_length, sizeof(malformed_length));
    invalid_package(invalid_type, sizeof(invalid_type));
    invalid_package(wrong_name, sizeof(wrong_name));
    invalid_package(qemu_zero, 8);
    puts("PASS: bounded AML _S5 package and sleep-type decoding");
    return 0;
}

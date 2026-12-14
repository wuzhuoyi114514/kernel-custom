#include "acpi.h"
#include "debug.h"
#include "errno.h"
#include "keyboard.h"
#include "memory.h"
#include "pit.h"

#define FADT_RESET_REG_SUP (1u << 10)
#define FADT_HW_REDUCED    (1u << 20)
#define FADT_HAS(field) (g_fadt->hdr.length >= offsetof(struct fadt, field) + sizeof(g_fadt->field))
#define GAS_MEMORY 0
#define GAS_IO     1
#define SCI_EN     (1u << 0)
#define SLP_TYP    (7u << 10)
#define SLP_EN     (1u << 13)

static struct multiboot_info *boot_info;
static struct rsdp_descriptor_v2 *g_rsdp;
static struct sdt_header *root;
static unsigned entry_size, entry_count;
static struct fadt *g_fadt;
static struct madt *g_madt;
static struct mcfg *g_mcfg;

/* Resolve the addresses while kernel_pd is active. User tasks inherit the
 * mappings, and a power syscall only needs the register values cached here. */
static struct {
    struct acpi_gas pm1a, pm1b, sleep, reset;
    uint8_t type_a, type_b, reset_value, enable;
    uint16_t smi_cmd;
    bool s5;
} power;

static bool checksum_ok(const void *data, size_t length)
{
    const uint8_t *bytes = data;
    uint8_t sum = 0;
    while (length--) sum += *bytes++;
    return sum == 0;
}

static bool valid_rsdp(const struct rsdp_descriptor_v2 *r, size_t available)
{
    if (available < sizeof(struct rsdp_descriptor) || memcmp(r->signature, ACPI_RSDP_SIG, 8) ||
        !checksum_ok(r, sizeof(struct rsdp_descriptor))) return false;
    if (r->revision == 0) return true;
    return r->revision >= 2 && available >= sizeof(*r) && r->length >= sizeof(*r) &&
           r->length <= available && checksum_ok(r, r->length);
}

static struct rsdp_descriptor_v2 *scan_rsdp(uintptr_t start, size_t length)
{
    for (size_t i = 0; i + sizeof(struct rsdp_descriptor) <= length; i += 16) {
        struct rsdp_descriptor_v2 *r = (void *)(start + i);
        if (valid_rsdp(r, length - i)) return r;
    }
    return NULL;
}

static struct rsdp_descriptor_v2 *find_rsdp(void)
{
    if (boot_info && (boot_info->flags & MB_INFO_ACPI_RSDP)) {
        struct rsdp_descriptor_v2 *r = (void *)boot_info->acpi_rsdp;
        return valid_rsdp(r, sizeof(boot_info->acpi_rsdp)) ? r : NULL;
    }
    /* Legacy BIOS, first KiB of EBDA followed by the ROM area. */
    uint16_t segment;
    __asm__ volatile("movw 0x40e, %0" : "=r"(segment));
    uintptr_t ebda = (uintptr_t)segment << 4;
    if (ebda >= 0x80000 && ebda <= 0x9fc00) {
        struct rsdp_descriptor_v2 *r = scan_rsdp(ebda, 1024);
        if (r) return r;
    }
    return scan_rsdp(0xe0000, 0x20000);
}

/* Do not narrow a firmware address or trust the table's length before
 * checking the physical range. Even a header can straddle two pages. */
static struct sdt_header *open_table(uint64_t address, const char *sig)
{
    if (!paging_map_acpi(boot_info, address, sizeof(struct sdt_header))) return NULL;
    struct sdt_header *h = (void *)(uintptr_t)address;
    if (memcmp(h->signature, sig, 4) || h->length < sizeof(*h) || h->length > 1024u * 1024u ||
        !paging_map_acpi(boot_info, address, h->length) || !checksum_ok(h, h->length))
        return NULL;
    return h;
}

static bool select_root(uint64_t address, const char *sig, unsigned width)
{
    struct sdt_header *h = open_table(address, sig);
    if (!h) return false;
    size_t length = h->length - sizeof(*h);
    if (!length || length % width || length / width > 4096) return false;
    root = h;
    entry_size = width;
    entry_count = length / width;
    return true;
}

static struct sdt_header *next_table(const char *sig, unsigned *index)
{
    while (*index < entry_count) {
        uint64_t address = 0;
        /* The 64-bit entries start at byte 36 and may be unaligned. */
        memcpy(&address, (const uint8_t *)(root + 1) + (*index)++ * entry_size, entry_size);
        struct sdt_header *h = open_table(address, sig);
        if (h) return h;
    }
    return NULL;
}

void *acpi_find_table(const char *sig)
{
    unsigned index = 0;
    return next_table(sig, &index);
}

void *acpi_get_rsdp(void) { return g_rsdp; }
struct madt *acpi_get_madt(void) { return g_madt; }
struct fadt *acpi_get_fadt(void) { return g_fadt; }
struct mcfg *acpi_get_mcfg(void) { return g_mcfg; }

static bool read_s5(struct sdt_header *h)
{
    return acpi_aml_s5((const uint8_t *)(h + 1), h->length - sizeof(*h),
                       &power.type_a, &power.type_b);
}

static bool find_s5(void)
{
    if (!FADT_HAS(dsdt)) return false;
    struct sdt_header *dsdt = NULL;
    if (FADT_HAS(x_dsdt) && g_fadt->x_dsdt)
        dsdt = open_table(g_fadt->x_dsdt, ACPI_DSDT_SIG);
    if (!dsdt) dsdt = open_table(g_fadt->dsdt, ACPI_DSDT_SIG);
    if (!dsdt) return false;
    if (read_s5(dsdt)) return true;
    unsigned index = 0;
    struct sdt_header *ssdt;
    while ((ssdt = next_table(ACPI_SSDT_SIG, &index))) {
        if (read_s5(ssdt)) return true;
    }
    return false;
}

/* ACPI fixed registers occupy a whole byte (reset, reduced sleep) or
 * word (PM1 control). AccessSize zero means infer it from BitWidth. */
static bool prepare_register(const struct acpi_gas *reg, unsigned bits)
{
    unsigned bytes = bits / 8;
    if (!reg->address || reg->register_bit_offset || reg->register_bit_width != bits ||
        (reg->access_size && reg->access_size != bytes)) return false;
    if (reg->address_space_id == GAS_IO) return reg->address <= 0x10000u - bytes;
    if (reg->address_space_id != GAS_MEMORY || reg->address > UINT32_MAX ||
        reg->address < IDENTITY_MAP_BYTES || (reg->address & (bytes - 1))) return false;
    uint32_t page = (uint32_t)reg->address & ~0xfffu;
    page_map(kernel_pd, page, page, PAGE_WRITE | PAGE_PCD | PAGE_PWT);
    return page_get_phys(kernel_pd, page) == page;
}

static bool prepare_pm1(struct acpi_gas *reg, const struct acpi_gas *extended,
                        uint32_t legacy, bool optional)
{
    if (extended && extended->address && prepare_register(extended, 16)) {
        *reg = *extended;
        return true;
    }
    if (!legacy) return optional && (!extended || !extended->address);
    if (g_fadt->pm1_cnt_len != 2) return false;
    *reg = (struct acpi_gas){ GAS_IO, 16, 0, 2, legacy };
    return prepare_register(reg, 16);
}

static bool prepare_s5(void)
{
    if (!find_s5()) return false;
    if (g_fadt->flags & FADT_HW_REDUCED) {
        if (!FADT_HAS(x_sleep_ctrl_reg) || !prepare_register(&g_fadt->x_sleep_ctrl_reg, 8))
            return false;
        power.sleep = g_fadt->x_sleep_ctrl_reg;
        return true;
    }
    if (g_fadt->smi_cmd <= UINT16_MAX) {
        power.smi_cmd = g_fadt->smi_cmd;
        power.enable = g_fadt->acpi_enable;
    }
    return prepare_pm1(&power.pm1a, FADT_HAS(x_pm1a_cnt_blk) ? &g_fadt->x_pm1a_cnt_blk : NULL,
                       g_fadt->pm1a_cnt_blk, false) &&
           prepare_pm1(&power.pm1b, FADT_HAS(x_pm1b_cnt_blk) ? &g_fadt->x_pm1b_cnt_blk : NULL,
                       g_fadt->pm1b_cnt_blk, true);
}

bool acpi_init(void)
{
    extern uint32_t g_mb_info_addr;
    boot_info = g_mb_info_addr <= IDENTITY_MAP_BYTES - sizeof(*boot_info) ?
                (void *)(uintptr_t)g_mb_info_addr : NULL;
    memset(&power, 0, sizeof(power));
    entry_count = 0;
    g_madt = NULL;
    g_fadt = NULL;
    g_mcfg = NULL;
    g_rsdp = find_rsdp();
    if (!g_rsdp || (!(g_rsdp->revision >= 2 && select_root(g_rsdp->xsdt_address, ACPI_XSDT_SIG, 8)) &&
                    !select_root(g_rsdp->rsdt_address, ACPI_RSDT_SIG, 4))) {
        dbg_warn("acpi", "no usable ACPI root table");
        return false;
    }
    dbg_info_kv("acpi", entry_size == 8 ? "XSDT" : "RSDT", (uint32_t)(uintptr_t)root);
    g_madt = acpi_find_table(ACPI_MADT_SIG);
    g_mcfg = acpi_find_table(ACPI_MCFG_SIG);
    g_fadt = acpi_find_table(ACPI_FADT_SIG);
    if (!g_fadt || !FADT_HAS(flags)) {
        g_fadt = NULL;
        dbg_warn("acpi", "FADT unavailable");
        return true;
    }
    if (FADT_HAS(reset_value) && (g_fadt->flags & FADT_RESET_REG_SUP) &&
        prepare_register(&g_fadt->reset_reg, 8)) {
        power.reset = g_fadt->reset_reg;
        power.reset_value = g_fadt->reset_value;
        dbg_info_kv("acpi", "RESET_REG", (uint32_t)power.reset.address);
    }
    power.s5 = prepare_s5();
    if (power.s5) {
        dbg_info_kv("acpi", power.sleep.address ? "SLEEP_CONTROL" : "PM1a_CNT",
                    (uint32_t)(power.sleep.address ? power.sleep.address : power.pm1a.address));
        dbg_info_kv("acpi", "S5 type A", power.type_a);
        dbg_info_kv("acpi", "S5 type B", power.type_b);
    } else {
        dbg_warn("acpi", "S5 unavailable");
    }
    return true;
}

static uint16_t read_pm1(const struct acpi_gas *reg)
{
    if (reg->address_space_id == GAS_IO) return inw((uint16_t)reg->address);
    return *(volatile uint16_t *)(uintptr_t)reg->address;
}

static void write_pm1(const struct acpi_gas *reg, uint16_t value)
{
    if (reg->address_space_id == GAS_IO) outw((uint16_t)reg->address, value);
    else *(volatile uint16_t *)(uintptr_t)reg->address = value;
}

static void write_byte(const struct acpi_gas *reg, uint8_t value)
{
    if (reg->address_space_id == GAS_IO) outb((uint16_t)reg->address, value);
    else *(volatile uint8_t *)(uintptr_t)reg->address = value;
}

static bool enable_acpi(void)
{
    uint16_t control = read_pm1(&power.pm1a);
    if (control == UINT16_MAX) return false;
    if (control & SCI_EN) return true;
    if (!power.smi_cmd || !power.enable) return false;
    outb(power.smi_cmd, power.enable);
    for (unsigned i = 0; i < 300; i++) {
        control = read_pm1(&power.pm1a);
        if (control == UINT16_MAX) return false;
        if (control & SCI_EN) return true;
        if (!pit_delay_ms(10)) break;
    }
    return false;
}

int acpi_shutdown(void)
{
    if (!power.s5) return -ENODEV;
    if (power.sleep.address) {
        dbg_info("acpi", "S5 via SLEEP_CONTROL");
        write_byte(&power.sleep, (power.type_a << 2) | (1u << 5));
    } else {
        if (!enable_acpi()) {
            dbg_warn("acpi", "SCI_EN unavailable");
            return -EIO;
        }
        uint16_t a = read_pm1(&power.pm1a);
        uint16_t b = power.pm1b.address ? read_pm1(&power.pm1b) : 0;
        if (a == UINT16_MAX || b == UINT16_MAX) return -EIO;
        a = (a & ~(SLP_TYP | SLP_EN)) | (power.type_a << 10);
        b = (b & ~(SLP_TYP | SLP_EN)) | (power.type_b << 10);
        dbg_info("acpi", "S5 via PM1");
        /* Program both types before asserting either sleep enable. */
        write_pm1(&power.pm1a, a);
        if (power.pm1b.address) write_pm1(&power.pm1b, b);
        write_pm1(&power.pm1a, a | SLP_EN);
        if (power.pm1b.address) write_pm1(&power.pm1b, b | SLP_EN);
    }
    pit_delay_ms(1000);
    return -EIO;
}

int acpi_reboot(void)
{
    if (power.reset.address) {
        dbg_info("acpi", "reboot via RESET_REG");
        /* RESET_REG can be write-only. Never read it to construct a value. */
        write_byte(&power.reset, power.reset_value);
        pit_delay_ms(100);
    }
    if (keyboard_request_reset()) pit_delay_ms(100);
    /* Last resort on PC chipsets with an accessible reset control port. */
    uint8_t control = inb(0xcf9);
    if (control != 0xff) {
        dbg_info("acpi", "reboot via chipset reset");
        outb(0xcf9, (control & ~0x0eu) | 2u);
        outb(0xcf9, (control & ~0x0eu) | 6u);
        pit_delay_ms(100);
    }
    return -EIO;
}

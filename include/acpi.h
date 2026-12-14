#ifndef ACPI_H
#define ACPI_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define ACPI_RSDP_SIG "RSD PTR "
#define ACPI_RSDT_SIG "RSDT"
#define ACPI_XSDT_SIG "XSDT"
#define ACPI_MADT_SIG "APIC"
#define ACPI_FADT_SIG "FACP"
#define ACPI_SRAT_SIG "SRAT"
#define ACPI_MCFG_SIG "MCFG"
#define ACPI_DSDT_SIG "DSDT"
#define ACPI_SSDT_SIG "SSDT"
#define ACPI_HPET_SIG "HPET"

#define ACPI_MADT_TYPE_LAPIC   0
#define ACPI_MADT_TYPE_IOAPIC  1
#define ACPI_MADT_TYPE_INT_SRC 2
#define ACPI_MADT_TYPE_NMI_SRC 3
#define ACPI_MADT_TYPE_LAPIC_NMI 4
#define ACPI_MADT_TYPE_LAPIC_ADDR 5
#define ACPI_MADT_TYPE_X2APIC  9
#define ACPI_MADT_TYPE_GICC    11
#define ACPI_MADT_TYPE_GICD    12

struct rsdp_descriptor {
    char signature[8];
    uint8_t checksum;
    char oem_id[6];
    uint8_t revision;
    uint32_t rsdt_address;
} __attribute__((packed));

struct rsdp_descriptor_v2 {
    char signature[8];
    uint8_t checksum;
    char oem_id[6];
    uint8_t revision;
    uint32_t rsdt_address;
    uint32_t length;
    uint64_t xsdt_address;
    uint8_t extended_checksum;
    uint8_t reserved[3];
} __attribute__((packed));

struct sdt_header {
    char signature[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oem_id[6];
    char oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed));

struct rsdt {
    struct sdt_header hdr;
    uint32_t sdt_ptrs[];
} __attribute__((packed));

struct xsdt {
    struct sdt_header hdr;
    uint64_t sdt_ptrs[];
} __attribute__((packed));

struct madt_entry_header {
    uint8_t type;
    uint8_t length;
} __attribute__((packed));

struct madt_lapic {
    struct madt_entry_header hdr;
    uint8_t acpi_id;
    uint8_t apic_id;
    uint32_t flags;
} __attribute__((packed));

struct madt_ioapic {
    struct madt_entry_header hdr;
    uint8_t ioapic_id;
    uint8_t reserved;
    uint32_t ioapic_addr;
    uint32_t global_sys_int_base;
} __attribute__((packed));

struct madt_int_src {
    struct madt_entry_header hdr;
    uint8_t bus;
    uint8_t bus_irq;
    uint32_t global_sys_int;
    uint16_t flags;
} __attribute__((packed));

struct madt_lapic_addr {
    struct madt_entry_header hdr;
    uint16_t reserved;
    uint64_t lapic_addr;
} __attribute__((packed));

struct madt {
    struct sdt_header hdr;
    uint32_t lapic_addr;
    uint32_t flags;
    struct madt_entry_header entries[];
} __attribute__((packed));

struct acpi_gas {
    uint8_t address_space_id;
    uint8_t register_bit_width;
    uint8_t register_bit_offset;
    uint8_t access_size;
    uint64_t address;
} __attribute__((packed));

struct fadt {
    struct sdt_header hdr;
    uint32_t firmware_ctrl;
    uint32_t dsdt;
    uint8_t reserved;
    uint8_t preferred_pm_profile;
    uint16_t sci_int;
    uint32_t smi_cmd;
    uint8_t acpi_enable;
    uint8_t acpi_disable;
    uint8_t s4bios_req;
    uint8_t reserved2;
    uint32_t pm1a_evt_blk;
    uint32_t pm1b_evt_blk;
    uint32_t pm1a_cnt_blk;
    uint32_t pm1b_cnt_blk;
    uint32_t pm2_cnt_blk;
    uint32_t pm_tmr_blk;
    uint32_t gpe0_blk;
    uint32_t gpe1_blk;
    uint8_t pm1_evt_len;
    uint8_t pm1_cnt_len;
    uint8_t pm2_cnt_len;
    uint8_t pm_tmr_len;
    uint8_t gpe0_blk_len;
    uint8_t gpe1_blk_len;
    uint8_t gpe1_base;
    uint8_t cst_cnt;
    uint16_t p_lvl2_lat;
    uint16_t p_lvl3_lat;
    uint16_t flush_size;
    uint16_t flush_stride;
    uint8_t duty_offset;
    uint8_t duty_width;
    uint8_t day_alrm;
    uint8_t mon_alrm;
    uint8_t century;
    uint16_t iapc_boot_arch;
    uint8_t reserved3;
    uint32_t flags;
    struct acpi_gas reset_reg;
    uint8_t reset_value;
    uint8_t reserved4[3];
    uint64_t x_firmware_ctrl;
    uint64_t x_dsdt;
    struct acpi_gas x_pm1a_evt_blk;
    struct acpi_gas x_pm1b_evt_blk;
    struct acpi_gas x_pm1a_cnt_blk;
    struct acpi_gas x_pm1b_cnt_blk;
    struct acpi_gas x_pm2_cnt_blk;
    struct acpi_gas x_pm_tmr_blk;
    struct acpi_gas x_gpe0_blk;
    struct acpi_gas x_gpe1_blk;
    struct acpi_gas x_sleep_ctrl_reg;
    struct acpi_gas x_sleep_status_reg;
} __attribute__((packed));

struct srat {
    struct sdt_header hdr;
    uint32_t reserved;
    uint64_t local_apic[];
} __attribute__((packed));

struct mcfg_entry {
    uint64_t base;
    uint16_t seg_group;
    uint8_t start_bus;
    uint8_t end_bus;
    uint32_t reserved;
} __attribute__((packed));

struct mcfg {
    struct sdt_header hdr;
    uint64_t reserved;
    struct mcfg_entry entries[];
} __attribute__((packed));

_Static_assert(offsetof(struct fadt, pm1a_cnt_blk) == 64, "FADT PM1a_CNT offset");
_Static_assert(offsetof(struct fadt, flags) == 112, "FADT flags offset");
_Static_assert(offsetof(struct fadt, reset_reg) == 116, "FADT reset register offset");
_Static_assert(offsetof(struct fadt, x_dsdt) == 140, "FADT X_DSDT offset");
_Static_assert(offsetof(struct fadt, x_pm1a_cnt_blk) == 172, "FADT X_PM1a_CNT offset");
_Static_assert(offsetof(struct fadt, x_sleep_ctrl_reg) == 244, "FADT sleep control offset");

bool acpi_init(void);
bool acpi_aml_s5(const uint8_t *aml, size_t length, uint8_t *type_a, uint8_t *type_b);
void *acpi_find_table(const char *sig);
void *acpi_get_rsdp(void);
struct madt *acpi_get_madt(void);
struct fadt *acpi_get_fadt(void);
struct mcfg *acpi_get_mcfg(void);
/* Successful power transitions never return. */
int acpi_shutdown(void);
int acpi_reboot(void);

#endif

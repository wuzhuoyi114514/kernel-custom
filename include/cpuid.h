#ifndef CPUID_H
#define CPUID_H

#include <stdint.h>
#include <stdbool.h>

#define CPUID_VENDOR_AMD    "AuthenticAMD"
#define CPUID_VENDOR_INTEL  "GenuineIntel"
#define CPUID_VENDOR_VMWARE "VMwareVMware"

struct cpu_info {
    char vendor[13];
    uint32_t max_leaf;
    uint32_t max_ext_leaf;
    uint32_t family;
    uint32_t model;
    uint32_t stepping;
    uint32_t brand_id;
    uint32_t clflush_size;
    uint32_t apic_id;
    bool has_pae;
    bool has_pse;
    bool has_pge;
    bool has_apic;
    bool has_acpi;
    bool has_msr;
    bool has_sse;
    bool has_sse2;
    bool has_sse3;
    bool has_ssse3;
    bool has_sse41;
    bool has_sse42;
    bool has_avx;
    bool has_x2apic;
    char brand_string[49];
};

void cpuid_init(void);
struct cpu_info *cpu_info_get(void);

#endif

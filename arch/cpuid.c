#include <stdint.h>
#include <stddef.h>
#include "string.h"
#include "cpuid.h"

static struct cpu_info g_cpu;

static inline void cpuid(uint32_t leaf, uint32_t *eax, uint32_t *ebx,
                         uint32_t *ecx, uint32_t *edx)
{
    __asm__ __volatile__("cpuid"
                         : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
                         : "a"(leaf));
}

static inline void cpuid_count(uint32_t leaf, uint32_t count,
                               uint32_t *eax, uint32_t *ebx,
                               uint32_t *ecx, uint32_t *edx)
{
    __asm__ __volatile__("cpuid"
                         : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
                         : "a"(leaf), "c"(count));
}

static void detect_vendor(void)
{
    uint32_t eax, ebx, ecx, edx;
    cpuid(0, &eax, &ebx, &ecx, &edx);

    g_cpu.max_leaf = eax;
    g_cpu.vendor[0]  = (char)(ebx & 0xFF);
    g_cpu.vendor[1]  = (char)((ebx >> 8) & 0xFF);
    g_cpu.vendor[2]  = (char)((ebx >> 16) & 0xFF);
    g_cpu.vendor[3]  = (char)((ebx >> 24) & 0xFF);
    g_cpu.vendor[4]  = (char)(edx & 0xFF);
    g_cpu.vendor[5]  = (char)((edx >> 8) & 0xFF);
    g_cpu.vendor[6]  = (char)((edx >> 16) & 0xFF);
    g_cpu.vendor[7]  = (char)((edx >> 24) & 0xFF);
    g_cpu.vendor[8]  = (char)(ecx & 0xFF);
    g_cpu.vendor[9]  = (char)((ecx >> 8) & 0xFF);
    g_cpu.vendor[10] = (char)((ecx >> 16) & 0xFF);
    g_cpu.vendor[11] = (char)((ecx >> 24) & 0xFF);
    g_cpu.vendor[12] = '\0';
}

static void detect_basic_features(void)
{
    uint32_t eax, ebx, ecx, edx;
    cpuid(1, &eax, &ebx, &ecx, &edx);

    g_cpu.stepping      = eax & 0xF;
    g_cpu.model         = (eax >> 4) & 0xF;
    g_cpu.family        = (eax >> 8) & 0xF;
    g_cpu.brand_id      = ebx & 0xFF;
    g_cpu.clflush_size  = ((ebx >> 8) & 0xFF) * 8;
    g_cpu.apic_id       = (ebx >> 24) & 0xFF;

    g_cpu.has_pae   = (edx >> 6) & 1;
    g_cpu.has_pse   = (edx >> 3) & 1;
    g_cpu.has_pge   = (edx >> 13) & 1;
    g_cpu.has_apic  = (edx >> 9) & 1;
    g_cpu.has_acpi  = (edx >> 22) & 1;
    g_cpu.has_msr   = (edx >> 5) & 1;
    g_cpu.has_sse   = (edx >> 25) & 1;
    g_cpu.has_sse2  = (edx >> 26) & 1;
    g_cpu.has_sse3  = (ecx >> 0) & 1;
    g_cpu.has_ssse3 = (ecx >> 9) & 1;
    g_cpu.has_sse41 = (ecx >> 19) & 1;
    g_cpu.has_sse42 = (ecx >> 20) & 1;
    g_cpu.has_avx   = (ecx >> 28) & 1;
    g_cpu.has_x2apic = (ecx >> 21) & 1;
}

static void detect_extended_features(void)
{
    uint32_t eax, ebx, ecx, edx;
    cpuid(0x80000000, &eax, &ebx, &ecx, &edx);
    g_cpu.max_ext_leaf = eax;

    if (g_cpu.max_ext_leaf >= 0x80000004) {
        uint32_t brand[12];
        for (int i = 0; i < 3; i++) {
            cpuid_count(0x80000002 + i, 0, &eax, &ebx, &ecx, &edx);
            brand[i * 4 + 0] = eax;
            brand[i * 4 + 1] = ebx;
            brand[i * 4 + 2] = ecx;
            brand[i * 4 + 3] = edx;
        }
        memcpy(g_cpu.brand_string, brand, 48);
        g_cpu.brand_string[48] = '\0';
    }
}

void cpuid_init(void)
{
    memset(&g_cpu, 0, sizeof(g_cpu));
    detect_vendor();
    detect_basic_features();
    detect_extended_features();
}

struct cpu_info *cpu_info_get(void)
{
    return &g_cpu;
}

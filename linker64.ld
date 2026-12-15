ENTRY(kmain64)

SECTIONS
{
    . = 1M;

    .text : ALIGN(4K) { text64_start = .; *(.text .text.*) }
    text64_end = ALIGN(4K);
    .rodata : ALIGN(4K) { *(.rodata .rodata.*) }
    .data : ALIGN(4K) { data64_start = .; *(.data .data.*) }
    ASSERT(data64_start <= 2M, "kernel text/rodata exceeds small-page mapping")
    .bss : ALIGN(4K) {
        *(COMMON)
        *(.bss .bss.*)
    }

    kernel64_end = .;
    ASSERT(kernel64_end <= 4M, "kernel overlaps low ELF64 window")
}

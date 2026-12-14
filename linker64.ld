ENTRY(kmain64)

SECTIONS
{
    . = 1M;

    .text : ALIGN(4K) { *(.text .text.*) }
    .rodata : ALIGN(4K) { *(.rodata .rodata.*) }
    .data : ALIGN(4K) { *(.data .data.*) }
    .bss : ALIGN(4K) {
        *(COMMON)
        *(.bss .bss.*)
    }

    kernel64_end = .;
}

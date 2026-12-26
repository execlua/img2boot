OUTPUT_FORMAT(elf32-i386)
ENTRY(_start)
SECTIONS {
    . = 0x8000;
    .text   : { *(.entry) *(.text*) }
    .rodata : { *(.rodata*) }
    .data   : { *(.data*) }
    .bss    : { __bss_start = .; *(.bss*) *(COMMON) __bss_end = .; }
    /DISCARD/ : { *(.note*) *(.comment*) *(.eh_frame*) }
    ASSERT(. <= 0x10000, "kernel must stay below 64 KiB")
}

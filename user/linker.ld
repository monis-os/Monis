/* Monis user programs: static ELF64 loaded at 4 MiB. */
ENTRY(_start)
SECTIONS
{
    . = 0x400000;
    .text : { *(.text .text.*) }
    .rodata ALIGN(4K) : { *(.rodata .rodata.*) }
    .data ALIGN(4K) : { *(.data .data.*) }
    .bss : { *(COMMON) *(.bss .bss.*) }
    /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) }
}

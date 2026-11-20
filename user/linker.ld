/* Monis user programs: static ELF64 loaded at 4 MiB.
 * The `note` PHDR carries .note.monis (from crt0), which the kernel loader
 * (kernel/proc/proc.c) reads to tell Monis binaries from Linux ones. */
ENTRY(_start)
PHDRS
{
    text PT_LOAD FLAGS(7);
    note PT_NOTE FLAGS(4);
}
SECTIONS
{
    . = 0x400000;
    .text : { *(.text .text.*) } :text
    .rodata ALIGN(4K) : { *(.rodata .rodata.*) } :text
    .note.monis : { KEEP(*(.note.monis)) } :text :note
    .data ALIGN(4K) : { *(.data .data.*) } :text
    .bss : { *(COMMON) *(.bss .bss.*) } :text
    /DISCARD/ : { *(.comment) *(.eh_frame*) }
}

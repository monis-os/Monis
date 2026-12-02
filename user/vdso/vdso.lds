/* page 0: ELF header, dynamic symbol tables, code (R+X); page 1: the vvar data (R, supplied by the kernel) */
SECTIONS
{
    . = SIZEOF_HEADERS;
    .hash          : { *(.hash) }        :text
    .gnu.hash      : { *(.gnu.hash) }
    .dynsym        : { *(.dynsym) }
    .dynstr        : { *(.dynstr) }
    .gnu.version   : { *(.gnu.version) }
    .gnu.version_d : { *(.gnu.version_d) }
    .dynamic       : { *(.dynamic) }     :text :dynamic
    .text          : { *(.text*) }       :text
    . = ALIGN(4096);
    .vvar          : { *(.vvar) }        :text
    /DISCARD/ : { *(.note*) *(.eh_frame*) *(.comment) *(.data*) *(.bss*) *(.got*) *(.plt*) *(.rela*) *(.interp) }
}
PHDRS
{
    text    PT_LOAD FILEHDR PHDRS FLAGS(5);
    dynamic PT_DYNAMIC FLAGS(4);
}

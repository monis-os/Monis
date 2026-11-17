/* Monis kernel: loaded at 1 MiB physical, runs at -2 GiB (higher half). */
ENTRY(_start)

KERNEL_VMA = 0xFFFFFFFF80000000;

SECTIONS
{
    . = 0x100000;
    _kernel_phys_start = .;

    /* Multiboot2 header + 32-bit bootstrap: identity-mapped, physical addresses. */
    .boot : {
        KEEP(*(.multiboot))
        *(.boot.text)
        *(.boot.data)
        *(.boot.bss)
    }

    . += KERNEL_VMA;

    .text ALIGN(4K) : AT(ADDR(.text) - KERNEL_VMA) {
        _text_start = .;
        *(.text .text.*)
        _text_end = .;
    }
    .rodata ALIGN(4K) : AT(ADDR(.rodata) - KERNEL_VMA) {
        *(.rodata .rodata.*)
    }
    .lkpi_init ALIGN(8) : AT(ADDR(.lkpi_init) - KERNEL_VMA) {
        __lkpi_init_start = .;
        KEEP(*(.lkpi_init))
        __lkpi_init_end = .;
    }
    .data ALIGN(4K) : AT(ADDR(.data) - KERNEL_VMA) {
        *(.data .data.*)
    }
    .bss ALIGN(4K) : AT(ADDR(.bss) - KERNEL_VMA) {
        _bss_start = .;
        *(COMMON)
        *(.bss .bss.*)
        _bss_end = .;
    }
    _kernel_end = ALIGN(4K);

    /DISCARD/ : {
        *(.note*)
        *(.comment)
        *(.eh_frame*)
    }
}

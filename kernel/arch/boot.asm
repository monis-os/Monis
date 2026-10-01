; Monis boot: Multiboot2 header and the 32-bit -> 64-bit long mode transition.
;
; GRUB enters _start in 32-bit protected mode, paging off, with
;   eax = 0x36D76289 (Multiboot2 magic), ebx = physical address of the boot info.
; We build temporary page tables that identity-map and direct-map the first 4 GiB
; and map the kernel image at -2 GiB, switch to long mode and call kmain.

MB2_MAGIC   equ 0xE85250D6
MB2_ARCH    equ 0

section .multiboot
align 8
mb2_header:
    dd MB2_MAGIC
    dd MB2_ARCH
    dd mb2_header_end - mb2_header
    dd 0x100000000 - (MB2_MAGIC + MB2_ARCH + (mb2_header_end - mb2_header))
<<<<<<< HEAD
    ; framebuffer request: 1920x1080x32, optional (text mode is accepted too).
    ; This is only a hint for bootloaders that pick the mode themselves;
    ; GRUB with the multiboot2 loader honours boot/grub.cfg's gfxpayload
    ; list instead, which carries the real fallback chain.
=======
    ; framebuffer request: 1920x1080x32 (the Tulpar's native panel; also
    ; matches OVMF/GOP's EDID-preferred mode under QEMU), optional -- GRUB's
    ; multiboot2 loader negotiates the actual mode from this header tag, not
    ; from grub.cfg's `gfxpayload` (that variable is for the Linux boot
    ; protocol); text mode is still accepted when a menu entry asks for it.
>>>>>>> worktree-agent-af94dbc2708775820
    align 8, db 0
    dw 5
    dw 1
    dd 20
    dd 1920
    dd 1080
    dd 32
    align 8, db 0
    ; end tag
    dw 0
    dw 0
    dd 8
mb2_header_end:

section .boot.text progbits alloc exec nowrite
bits 32
global _start
_start:
    cli
    cld
    mov esp, boot_stack_top
    mov edi, eax                    ; magic -> first kmain argument
    mov esi, ebx                    ; boot info -> second kmain argument

    ; Is CPUID available? (the ID flag in EFLAGS must be toggleable)
    pushfd
    pop eax
    mov ecx, eax
    xor eax, 1 << 21
    push eax
    popfd
    pushfd
    pop eax
    push ecx
    popfd
    cmp eax, ecx
    je .no_long_mode

    ; Long mode support?
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb .no_long_mode
    mov eax, 0x80000001
    cpuid
    test edx, 1 << 29
    jz .no_long_mode
    mov ebp, edx                    ; keep extended features (NX = bit 20)

    ; PML4[0] and PML4[256] -> pdpt_low (identity + direct map of 4 GiB)
    mov eax, pdpt_low
    or eax, 0x3
    mov [pml4], eax
    mov [pml4 + 256 * 8], eax
    ; PML4[511] -> pdpt_high (kernel image at -2 GiB)
    mov eax, pdpt_high
    or eax, 0x3
    mov [pml4 + 511 * 8], eax

    ; pdpt_low[0..3] -> four page directories covering 0..4 GiB
    mov eax, pd_tables
    or eax, 0x3
    mov [pdpt_low], eax
    add eax, 0x1000
    mov [pdpt_low + 8], eax
    add eax, 0x1000
    mov [pdpt_low + 16], eax
    add eax, 0x1000
    mov [pdpt_low + 24], eax

    ; pdpt_high[510], [511] -> the first two GiB (the kernel lives in the first one)
    mov eax, pd_tables
    or eax, 0x3
    mov [pdpt_high + 510 * 8], eax
    add eax, 0x1000
    mov [pdpt_high + 511 * 8], eax

    ; 2048 x 2 MiB pages: present | writable | huge
    xor ecx, ecx
.fill_pd:
    mov eax, ecx
    shl eax, 21
    or eax, 0x83
    mov [pd_tables + ecx * 8], eax
    mov dword [pd_tables + ecx * 8 + 4], 0
    inc ecx
    cmp ecx, 2048
    jne .fill_pd

    mov eax, pml4
    mov cr3, eax

    mov eax, cr4
    or eax, 1 << 5                  ; PAE
    mov cr4, eax

    mov ecx, 0xC0000080             ; EFER
    rdmsr
    or eax, 1 << 8                  ; LME
    test ebp, 1 << 20
    jz .no_nx
    or eax, 1 << 11                 ; NXE
.no_nx:
    wrmsr

    mov eax, cr0
    or eax, (1 << 31) | (1 << 16)   ; PG | WP
    mov cr0, eax

    lgdt [gdt64_ptr]
    jmp 0x08:long_mode_entry

.no_long_mode:
    mov esi, msg_no64
    mov edi, 0xB8000
.print:
    lodsb
    test al, al
    jz .hang
    mov ah, 0x4F
    stosw
    jmp .print
.hang:
    hlt
    jmp .hang

bits 64
long_mode_entry:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor eax, eax
    mov fs, ax
    mov gs, ax
    mov rax, higher_half_entry
    jmp rax

section .boot.data progbits alloc write noexec
align 16
gdt64:
    dq 0
    dq 0x00AF9A000000FFFF           ; 0x08: 64-bit kernel code
    dq 0x00CF92000000FFFF           ; 0x10: kernel data
gdt64_end:
gdt64_ptr:
    dw gdt64_end - gdt64 - 1
    dd gdt64
msg_no64:
    db "Monis needs a 64-bit (x86_64) CPU. System halted.", 0

section .boot.bss nobits alloc write noexec
align 4096
pml4:       resb 4096
pdpt_low:   resb 4096
pdpt_high:  resb 4096
pd_tables:  resb 4096 * 4
boot_stack: resb 16384
boot_stack_top:

section .text
bits 64
extern kmain
higher_half_entry:
    mov rsp, kernel_stack_top
    xor ebp, ebp
    mov edi, edi                    ; upper halves are undefined after the mode switch
    mov esi, esi
    call kmain
.halt:
    cli
    hlt
    jmp .halt

section .bss
align 16
global kernel_stack_bottom
global kernel_stack_top
kernel_stack_bottom:
    resb 32768
kernel_stack_top:

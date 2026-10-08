; WP-244: application processor trampoline. This blob is copied to a free page below 1 MiB
; (smp.c picks it from the Multiboot memory map). A started AP begins in real mode with
; CS = page >> 4, IP = 0, so everything here is addressed relative to ap_tramp_start (the code is
; position independent apart from the few absolute operands smp.c patches into the copy).
;
;   real mode -> 32-bit protected (tiny GDT) -> long mode on the BOOT page tables (identity
;   map of the low 4 GiB, still intact in the kernel image) -> ap_t_entry(index) on the shared
;   bootstrap stack. ap_main then moves to kernel_pml4 and its own stack.
bits 16
section .rodata
align 16
global ap_tramp_start, ap_tramp_end
global ap_t_gdtr, ap_t_p32off, ap_t_p64off, ap_t_cr3, ap_t_efer, ap_t_stack, ap_t_entry
global ap_t_index, ap_t_started, ap_t_pm32, ap_t_lm

ap_tramp_start:
    cli
    cld
    mov ax, cs
    mov ds, ax
    movzx ebx, ax
    shl ebx, 4                      ; ebx = physical base of this page (kept to the end)
    mov dword [ap_t_started - ap_tramp_start], 1
    lgdt [ap_t_gdtr - ap_tramp_start]
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    db 0x66, 0xEA                   ; jmp 0x08:pm32 (16:32, offset patched by smp.c)
ap_t_p32off: dd 0
    dw 0x08

bits 32
ap_t_pm32:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor eax, eax
    mov fs, ax
    mov gs, ax
    mov eax, cr4
    or eax, 1 << 5                  ; PAE
    mov cr4, eax
    mov eax, [ebx + ap_t_cr3 - ap_tramp_start]
    mov cr3, eax
    mov eax, [ebx + ap_t_efer - ap_tramp_start]
    or eax, 1 << 8                  ; LME (NXE as the BSP has it)
    xor edx, edx
    mov ecx, 0xC0000080
    wrmsr
    mov eax, cr0
    or eax, (1 << 31) | (1 << 16)   ; PG | WP
    mov cr0, eax
    db 0xEA                         ; jmp 0x18:lm (offset patched by smp.c)
ap_t_p64off: dd 0
    dw 0x18

bits 64
ap_t_lm:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor eax, eax
    mov fs, ax
    mov gs, ax
    mov ebx, ebx                    ; upper halves are undefined after the mode switch
    mov rsp, [rbx + ap_t_stack - ap_tramp_start]
    mov rax, [rbx + ap_t_entry - ap_tramp_start]
    mov edi, [rbx + ap_t_index - ap_tramp_start]
    xor ebp, ebp
    call rax
.halt:
    cli
    hlt
    jmp .halt

align 8
ap_t_gdtr:
    dw ap_t_gdt_end - ap_t_gdt - 1
    dd 0                            ; patched: base + (ap_t_gdt - ap_tramp_start)
    dw 0
ap_t_gdt:
    dq 0
    dq 0x00CF9A000000FFFF           ; 0x08 32-bit code
    dq 0x00CF92000000FFFF           ; 0x10 data
    dq 0x00AF9A000000FFFF           ; 0x18 64-bit code
ap_t_gdt_end:
ap_t_cr3:     dq 0
ap_t_efer:    dq 0
ap_t_stack:   dq 0
ap_t_entry:   dq 0
ap_t_index:   dq 0
ap_t_started: dd 0
    dd 0
ap_tramp_end:
global ap_t_gdt

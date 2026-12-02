; Monis user-mode entry point. The kernel leaves [rsp] = argc, [rsp+8] = argv[].
bits 64
section .text
global _start
extern main
extern exit
_start:
    xor ebp, ebp
    mov rdi, [rsp]
    lea rsi, [rsp + 8]
    and rsp, -16
    call main
    mov edi, eax
    call exit
.hang:
    jmp .hang

; ELF note identifying this binary as Monis (PERS_MONIS); its absence means
; PERS_LINUX. namesz 6 "Monis\0", descsz 0, type 1. See kernel/include/elf.h
; and the `note` PHDR in user/linker.ld.
section .note.monis
align 4
dd 6                    ; namesz
dd 0                    ; descsz
dd 1                    ; type
db "Monis", 0, 0, 0     ; name, padded 6 -> 8 bytes

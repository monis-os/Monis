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

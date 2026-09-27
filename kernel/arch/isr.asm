; Interrupt entry stubs. Every vector pushes an error code (the CPU's, or 0) and
; its vector number, then jumps to isr_common, which saves all general purpose
; registers as a `struct regs` and calls isr_dispatch(struct regs *).
bits 64
section .text
extern isr_dispatch
global isr_return
global isr_stub_table

%assign i 0
%rep 256
isr_stub_ %+ i:
%if !(i == 8 || (i >= 10 && i <= 14) || i == 17 || i == 21 || i == 29 || i == 30)
    push qword 0
%endif
    push qword i
    jmp isr_common
%assign i i + 1
%endrep

isr_common:
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
    cld
    mov rdi, rsp
    call isr_dispatch
; New tasks start here too: their kernel stack is prepared so that
; context_switch "returns" into isr_return with rsp at a trap frame.
isr_return:
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
    add rsp, 16                     ; vector number + error code
    iretq

; `syscall` instruction entry (Linux programs use it; Monis programs may too).
; SFMASK clears IF, so nothing can interrupt us before we are on the kernel stack.
; The frame built here is exactly what `int 0x80` would have pushed, so the rest
; (isr_common -> isr_dispatch -> isr_return -> iretq) is shared.
global syscall_entry
global syscall_kstack_top
syscall_entry:
    mov [rel syscall_user_rsp], rsp
    mov rsp, [rel syscall_kstack_top]
    push qword 0x1B                 ; ss: user data | 3
    push qword [rel syscall_user_rsp] ; rsp
    push r11                        ; rflags (saved by syscall)
    push qword 0x23                 ; cs: user code | 3
    push rcx                        ; rip (saved by syscall)
    push qword 0                    ; error code
    push qword 0x80                 ; dispatched like int 0x80
    jmp isr_common

section .data
align 8
syscall_kstack_top: dq 0
syscall_user_rsp:   dq 0

section .rodata
align 8
isr_stub_table:
%assign i 0
%rep 256
    dq isr_stub_ %+ i
%assign i i + 1
%endrep

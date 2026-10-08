; Interrupt entry stubs. Every vector pushes an error code (the CPU's, or 0) and
; its vector number, then jumps to isr_common, which saves all general purpose
; registers as a `struct regs` and calls isr_dispatch(struct regs *).
;
; WP-244: GS. The kernel's GS base is the CPU's `struct cpu`. Every entry from user mode
; (frame CS with RPL 3) does `swapgs` first and every return to user mode does it last, so the
; user's GS base lives in MSR KERNEL_GS_BASE while the kernel runs. Entries from the kernel
; never swap.
bits 64
section .text
extern isr_dispatch
extern in_panic
global isr_return
global isr_stub_table

%assign i 0
%rep 256
isr_stub_ %+ i:
%if i == 2
    ; NMI: while the system is panicking every other CPU is stopped through this vector.
    ; Touches no per-CPU state (GS may still be the user's base in the swapgs windows).
    cmp byte [rel in_panic], 0
    je .nmi_normal
    cli
.nmi_halt:
    hlt
    jmp .nmi_halt
.nmi_normal:
%endif
%if !(i == 8 || (i >= 10 && i <= 14) || i == 17 || i == 21 || i == 29 || i == 30)
    push qword 0
%endif
    push qword i
    jmp isr_common
%assign i i + 1
%endrep

isr_common:
    test qword [rsp + 24], 3        ; frame: vector, error code, rip, cs
    jz isr_common_body
    swapgs
isr_common_body:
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
    test qword [rsp + 8], 3         ; returning to user mode: hand GS back to the user
    jz .to_kernel
    swapgs
.to_kernel:
    iretq

; `syscall` instruction entry (Linux programs use it; Monis programs may too).
; SFMASK clears IF, so nothing can interrupt us before we are on the kernel stack.
; The frame built here is exactly what `int 0x80` would have pushed, so the rest
; (isr_common_body -> isr_dispatch -> isr_return -> iretq) is shared.
global syscall_entry
syscall_entry:
    swapgs                          ; per-CPU data through gs (struct cpu in smp.h)
    mov [gs:24], rsp                ; cpu.user_rsp
    mov rsp, [gs:16]                ; cpu.kstack_top
    push qword 0x1B                 ; ss: user data | 3
    push qword [gs:24]              ; rsp
    push r11                        ; rflags (saved by syscall)
    push qword 0x23                 ; cs: user code | 3
    push rcx                        ; rip (saved by syscall)
    push qword 0                    ; error code
    push qword 0x80                 ; dispatched like int 0x80
    jmp isr_common_body             ; swapgs already done above

section .rodata
align 8
isr_stub_table:
%assign i 0
%rep 256
    dq isr_stub_ %+ i
%assign i i + 1
%endrep

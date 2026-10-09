; void context_switch(uint64_t *save_sp, uint64_t load_sp)
; Saves the callee-saved registers on the current kernel stack, stores rsp in
; *save_sp, switches to load_sp and restores the other task's registers.
bits 64
section .text
global context_switch
context_switch:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov [rdi], rsp
    mov rsp, rsi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

; WP-250: first instruction of a kernel thread (kthread_create): r12 = function, r13 = argument.
; The thread owns the BKL it was switched in with; a function that returns ends up in a cli/hlt loop.
global kthread_first_run
kthread_first_run:
    mov rdi, r13
    call r12
.dead:
    cli
    hlt
    jmp .dead

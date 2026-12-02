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

; WP-313: Preemptible kernel thread entry point (runs with BKL held, IF=0 like all kernel code)
global kthread_first_run
extern task_exit
kthread_first_run:
    cli                     ; preserve kernel BKL invariant (IF=0 while holding BKL)
    mov rdi, r13            ; arg: data
    call r12                ; invoke threadfn(data)
    mov edi, eax            ; return status
    call task_exit
.hang:
    hlt
    jmp .hang

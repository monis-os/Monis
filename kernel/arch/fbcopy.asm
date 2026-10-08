; WP-242: copy to the write-combining framebuffer with non-temporal 16-byte stores.
; void fb_copy_nt(void *dst /*rdi, 16-aligned*/, const void *src /*rsi*/, size_t bytes /*rdx, multiple of 64*/)
; The kernel is entered from user mode with live user xmm registers, so xmm0-3 are saved and restored.
bits 64
section .text
global fb_copy_nt

fb_copy_nt:
    shr rdx, 6
    jz .done
    sub rsp, 64
    movdqu [rsp], xmm0
    movdqu [rsp + 16], xmm1
    movdqu [rsp + 32], xmm2
    movdqu [rsp + 48], xmm3
.loop:
    movdqu xmm0, [rsi]
    movdqu xmm1, [rsi + 16]
    movdqu xmm2, [rsi + 32]
    movdqu xmm3, [rsi + 48]
    movntdq [rdi], xmm0
    movntdq [rdi + 16], xmm1
    movntdq [rdi + 32], xmm2
    movntdq [rdi + 48], xmm3
    add rsi, 64
    add rdi, 64
    dec rdx
    jnz .loop
    sfence
    movdqu xmm0, [rsp]
    movdqu xmm1, [rsp + 16]
    movdqu xmm2, [rsp + 32]
    movdqu xmm3, [rsp + 48]
    add rsp, 64
.done:
    ret

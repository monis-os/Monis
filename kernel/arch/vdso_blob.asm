; WP-247: the vDSO shared object (build/vdso.so) as bytes inside the kernel
section .rodata
global vdso_image_start
global vdso_image_end
align 16
vdso_image_start:
    incbin "build/vdso.so"
vdso_image_end:

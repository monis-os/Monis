#pragma once
/* Linux-personality syscall dispatch (kernel/linux/). See kernel/linux/linux_abi.h
 * (WP-187 step 3) for the ABI structures and syscall numbers. */
struct regs;

/* Handles one syscall for a PERS_LINUX task; writes the result into r->rax. */
void linux_syscall(struct regs *r);

/* The Linux sysroot overlay decision (WP-201 step 1): true and `out` filled
 * with "/linux"+path when `path` is an absolute path outside /proc, /dev,
 * /home, /tmp (so callers should try `out` before falling back to `path`
 * itself); false otherwise. Shared with the ELF loader (kernel/proc/proc.c)
 * for resolving PT_INTERP interpreter paths. */
bool linux_overlay_path(const char *path, char *out, size_t outsz);

/* Top of the Linux mmap/interpreter placement area: mmap() searches for a
 * gap top-down starting here (kernel/linux/linux_syscall.c), and the ELF
 * loader maps the PT_INTERP dynamic linker (ET_DYN) just below it
 * (kernel/proc/proc.c) so both stay out of each other's way automatically
 * via the normal VMA-overlap check (WP-201 step 2). */
#define LINUX_MMAP_TOP 0x00007F0000000000ULL

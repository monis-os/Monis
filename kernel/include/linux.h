#pragma once
/* Linux-personality syscall dispatch (kernel/linux/). See kernel/linux/linux_abi.h
 * (WP-187 step 3) for the ABI structures and syscall numbers. */
struct regs;

/* Handles one syscall for a PERS_LINUX task; writes the result into r->rax. */
void linux_syscall(struct regs *r);

/* Linux-personality syscall dispatch: entered for PERS_LINUX tasks from
 * syscall_dispatch() in kernel/core/syscall.c. Stub for now (WP-187 step 2);
 * a real table lands in step 4 (kernel/linux/linux_abi.h, step 3, has the types). */
#include "arch.h"
#include "lib.h"
#include "linux.h"
#include "monis/abi.h"

void linux_syscall(struct regs *r)
{
    kprintf("linux: unimplemented syscall %lld\n", (long long)r->rax);
    r->rax = (uint64_t)-ENOSYS;
}

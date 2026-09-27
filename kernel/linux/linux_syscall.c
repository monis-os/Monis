/* Linux-personality syscall dispatch: entered for PERS_LINUX tasks from
 * syscall_dispatch() in kernel/core/syscall.c. Stub for now (WP-187 step 2);
 * a real table lands in step 4 (kernel/linux/linux_abi.h, step 3, has the types). */
#include "arch.h"
#include "lib.h"
#include "linux.h"
#include "linux_abi.h"
#include "monis/abi.h"

/* Every Monis errno value (include/monis/abi.h) already uses the Linux number
 * for that error - it was Linux-derived to begin with - so there is nothing
 * to renumber today. Kept as a real function (not a macro) so a future Monis
 * errno that diverges from Linux has one place to add the mapping. */
int monis_to_linux_errno(int e)
{
    return e;
}

void linux_syscall(struct regs *r)
{
    kprintf("linux: unimplemented syscall %lld\n", (long long)r->rax);
    r->rax = (uint64_t)-ENOSYS;
}

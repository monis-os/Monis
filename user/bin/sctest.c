/* sctest (WP-187 step 1): exercise SYS_WRITE via both entry paths -
 * the `syscall` instruction and the legacy `int 0x80` - to prove the
 * new syscall_entry stub in kernel/arch/isr.asm builds an equivalent
 * trap frame. */
#include <monis/abi.h>

static long do_syscall(long num, long a1, long a2, long a3)
{
    long ret;
    __asm__ volatile(
        "syscall"
        : "=a"(ret)
        : "a"(num), "D"(a1), "S"(a2), "d"(a3)
        : "rcx", "r11", "memory");
    return ret;
}

static long do_int80(long num, long a1, long a2, long a3)
{
    long ret;
    __asm__ volatile(
        "int $0x80"
        : "=a"(ret)
        : "a"(num), "D"(a1), "S"(a2), "d"(a3)
        : "memory");
    return ret;
}

int main(void)
{
    const char msg1[] = "syscall ok\n";
    const char msg2[] = "int 0x80 ok\n";
    do_syscall(SYS_WRITE, 1, (long)msg1, sizeof msg1 - 1);
    do_int80(SYS_WRITE, 1, (long)msg2, sizeof msg2 - 1);
    return 0;
}

/* cowtest (WP-191): exercises copy-on-write fork.
 *
 * Allocates 8 MiB with malloc, writes a pattern, forks 20 children that each
 * modify part of it and verify the parent's data is unchanged in them, while
 * the parent verifies its own copy stays intact; also does a couple of nested
 * forks. Prints free-page count before/after (SYS_SYSINFO) to show fork no
 * longer copies eagerly, plus timing for 20 forks (uptime_ms). */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>
#include <monis/abi.h>
#include <monis.h>

#define BUF_SIZE   (8 * 1024 * 1024)
#define N_CHILDREN 20

static unsigned char *buf;

static unsigned char pat(size_t i) { return (unsigned char)(i * 131 + 7); }

static void fill_pattern(void)
{
    for (size_t i = 0; i < BUF_SIZE; i++)
        buf[i] = pat(i);
}

static int check_pattern(size_t from, size_t to)
{
    for (size_t i = from; i < to; i++)
        if (buf[i] != pat(i))
            return 0;
    return 1;
}

static int check_flipped(size_t from, size_t to)
{
    for (size_t i = from; i < to; i++)
        if (buf[i] != (unsigned char)~pat(i))
            return 0;
    return 1;
}

static int child_body(int idx)
{
    size_t chunk = BUF_SIZE / N_CHILDREN;
    size_t from = (size_t)idx * chunk;
    size_t to = from + chunk;

    /* nested fork: a grandchild also mutates its own region and must not
     * disturb this child's or the parent's view of the buffer. */
    pid_t gpid = fork();
    if (gpid < 0) {
        printf("cowtest: nested fork failed\n");
        _exit(1);
    }
    if (gpid == 0) {
        for (size_t i = from; i < from + chunk / 2; i++)
            buf[i] = (unsigned char)(pat(i) ^ 0xFF);
        int ok = check_pattern(from + chunk / 2, to);   /* rest of its own slice: untouched */
        _exit(ok ? 0 : 1);
    }
    int gstatus = 0;
    waitpid(gpid, &gstatus, 0);
    if (!WIFEXITED(gstatus) || WEXITSTATUS(gstatus) != 0) {
        printf("cowtest: grandchild %d failed\n", idx);
        _exit(1);
    }

    /* This child must still see the ORIGINAL pattern everywhere (the
     * grandchild's writes must not have leaked back into it). */
    if (!check_pattern(0, BUF_SIZE)) {
        printf("cowtest: child %d sees corrupted parent data before its own write\n", idx);
        _exit(1);
    }

    for (size_t i = from; i < to; i++)
        buf[i] = (unsigned char)~pat(i);

    if (!check_flipped(from, to)) {
        printf("cowtest: child %d readback of its own write failed\n", idx);
        _exit(1);
    }
    /* Everything outside this child's slice must still read as the original
     * parent pattern (proves COW isolation between siblings). */
    if (from > 0 && !check_pattern(0, from)) {
        printf("cowtest: child %d saw a sibling's write below its slice\n", idx);
        _exit(1);
    }
    if (to < BUF_SIZE && !check_pattern(to, BUF_SIZE)) {
        printf("cowtest: child %d saw a sibling's write above its slice\n", idx);
        _exit(1);
    }
    _exit(0);
}

int main(void)
{
    buf = malloc(BUF_SIZE);
    if (!buf) {
        printf("cowtest: malloc failed\n");
        return 1;
    }
    fill_pattern();

    struct sysinfo si_before, si_after;
    sysinfo(&si_before);
    printf("cowtest: free pages before fork: %llu KiB\n",
           (unsigned long long)(si_before.free_ram / 1024));

    int64_t t0 = uptime_ms();

    pid_t pids[N_CHILDREN];
    for (int i = 0; i < N_CHILDREN; i++) {
        pid_t pid = fork();
        if (pid < 0) {
            printf("cowtest: fork %d failed\n", i);
            return 1;
        }
        if (pid == 0)
            return child_body(i);           /* never returns */
        pids[i] = pid;
    }

    int64_t t1 = uptime_ms();

    sysinfo(&si_after);
    printf("cowtest: free pages right after %d forks: %llu KiB\n",
           N_CHILDREN, (unsigned long long)(si_after.free_ram / 1024));
    printf("cowtest: %d forks took %lld ms\n", N_CHILDREN, (long long)(t1 - t0));

    int failures = 0;
    for (int i = 0; i < N_CHILDREN; i++) {
        int status = 0;
        waitpid(pids[i], &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            printf("cowtest: child %d failed (status=%d)\n", i, status);
            failures++;
        }
    }

    /* The parent's own view of the buffer must be exactly the original
     * pattern: no child's write should ever have been visible here. */
    if (!check_pattern(0, BUF_SIZE)) {
        printf("cowtest: parent buffer corrupted after children ran\n");
        failures++;
    }

    struct sysinfo si_final;
    sysinfo(&si_final);
    printf("cowtest: free pages after all children reaped: %llu KiB\n",
           (unsigned long long)(si_final.free_ram / 1024));

    if (failures) {
        printf("cowtest: %d failure(s)\n", failures);
        return 1;
    }
    printf("cowtest ok\n");
    return 0;
}

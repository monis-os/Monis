/* vmtest-linux (WP-193): a freestanding (-nostdlib -static) Linux x86_64 test
 * program exercising the Monis kernel's Linux mmap/munmap/mprotect/brk.
 * No libc is available in this build (musl-gcc wasn't found in WSL), so every
 * syscall is issued directly and only a handful of tiny helpers replace libc.
 * Built with: gcc -static -nostdlib -fno-stack-protector -o vmtest-linux vmtest-linux.c
 * Installed at /linux/bin/vmtest-linux by the Makefile (like third_party/linux-bin/busybox). */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;

static i64 syscall6(i64 n, i64 a1, i64 a2, i64 a3, i64 a4, i64 a5, i64 a6)
{
    i64 ret;
    register i64 r10 __asm__("r10") = a4;
    register i64 r8  __asm__("r8")  = a5;
    register i64 r9  __asm__("r9")  = a6;
    __asm__ volatile("syscall"
        : "=a"(ret)
        : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8), "r"(r9)
        : "rcx", "r11", "memory");
    return ret;
}
#define SYS0(n) syscall6(n,0,0,0,0,0,0)
#define SYS1(n,a) syscall6(n,(i64)(a),0,0,0,0,0)
#define SYS2(n,a,b) syscall6(n,(i64)(a),(i64)(b),0,0,0,0)
#define SYS3(n,a,b,c) syscall6(n,(i64)(a),(i64)(b),(i64)(c),0,0,0)
#define SYS4(n,a,b,c,d) syscall6(n,(i64)(a),(i64)(b),(i64)(c),(i64)(d),0,0)
#define SYS6(n,a,b,c,d,e,f) syscall6(n,(i64)(a),(i64)(b),(i64)(c),(i64)(d),(i64)(e),(i64)(f))

#define SYS_read 0
#define SYS_write 1
#define SYS_open 2
#define SYS_close 3
#define SYS_fstat 5
#define SYS_mmap 9
#define SYS_mprotect 10
#define SYS_munmap 11
#define SYS_brk 12
#define SYS_fork 57
#define SYS_wait4 61
#define SYS_exit 60
#define SYS_exit_group 231
#define SYS_sysinfo 99

#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_PRIVATE 2
#define MAP_ANONYMOUS 0x20
#define MAP_FIXED 0x10

static int failures = 0;

static u64 kstrlen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void kputs(const char *s) { SYS3(SYS_write, 1, s, kstrlen(s)); }

static void kputnum(i64 v)
{
    char buf[24];
    int neg = v < 0;
    if (neg) v = -v;
    int i = 23;
    buf[i--] = 0;
    if (v == 0) buf[i--] = '0';
    while (v) { buf[i--] = '0' + (v % 10); v /= 10; }
    if (neg) buf[i--] = '-';
    kputs(&buf[i + 1]);
}

static void ok(const char *what) { kputs("[PASS] "); kputs(what); kputs("\n"); }
static void fail(const char *what) { kputs("[FAIL] "); kputs(what); kputs("\n"); failures++; }

/* struct sysinfo layout matches the kernel's linux_abi.h (Linux ABI, stable). */
struct linux_sysinfo {
    i64 uptime;
    u64 loads[3];
    u64 totalram, freeram, sharedram, bufferram;
    u64 totalswap, freeswap;
    u32 procs;
    u32 pad;
    u64 totalhigh, freehigh;
    u32 mem_unit;
    char _f[20 - 2 * 8 - 4];
};

static u64 free_kib(void)
{
    struct linux_sysinfo si;
    if (SYS1(SYS_sysinfo, &si) < 0)
        return 0;
    return si.freeram / 1024;
}

static void test_mmap_anon_sparse(void)
{
    const u64 len = 64 * 1024 * 1024;
    u64 before = free_kib();
    void *p = (void *)SYS6(SYS_mmap, 0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if ((i64)p < 0 || (i64)p == 0) { fail("mmap anon 64MiB"); return; }
    /* touch sparsely: one byte per 256 KiB -> at most 256 pages resident */
    for (u64 off = 0; off < len; off += 256 * 1024)
        ((volatile unsigned char *)p)[off] = (unsigned char)(off >> 18);
    u64 after = free_kib();
    /* barely drops: touched <= 256 pages (1 MiB), nowhere near the full 64 MiB */
    if (before && after && before - after > 8 * 1024)
        fail("mmap anon sparse: free memory dropped too much (not lazily paged?)");
    else
        ok("mmap anon 64MiB touched sparsely (free memory barely drops)");
    for (u64 off = 0; off < len; off += 256 * 1024)
        if (((volatile unsigned char *)p)[off] != (unsigned char)(off >> 18))
            { fail("mmap anon sparse readback"); break; }
    SYS2(SYS_munmap, p, len);
}

static void test_file_mmap(void)
{
    const char *path = "/usr/share/netsurf/Messages";
    i64 fd = SYS2(SYS_open, path, 0 /* O_RDONLY */);
    if (fd < 0) { fail("file mmap: open Messages"); return; }
    char rbuf[4096];
    i64 n = SYS3(SYS_read, fd, rbuf, sizeof rbuf);
    if (n <= 0) { fail("file mmap: read Messages"); SYS1(SYS_close, fd); return; }
    void *m = (void *)SYS6(SYS_mmap, 0, sizeof rbuf, PROT_READ, MAP_PRIVATE, fd, 0);
    if ((i64)m < 0) { fail("file mmap: mmap Messages"); SYS1(SYS_close, fd); return; }
    int diff = 0;
    for (i64 i = 0; i < n; i++)
        if (((unsigned char *)m)[i] != (unsigned char)rbuf[i]) { diff = 1; break; }
    if (diff)
        fail("file mmap: content differs from read()");
    else
        ok("file mmap of /usr/share/netsurf/Messages matches read()");
    SYS2(SYS_munmap, m, sizeof rbuf);
    SYS1(SYS_close, fd);
}

static void test_mprotect_segv(void)
{
    const u64 len = 4096;
    void *p = (void *)SYS6(SYS_mmap, 0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if ((i64)p < 0) { fail("mprotect: mmap"); return; }
    ((volatile unsigned char *)p)[0] = 42;
    if (SYS3(SYS_mprotect, p, len, PROT_READ) < 0) { fail("mprotect RW->R"); return; }

    i64 pid = SYS0(SYS_fork);
    if (pid < 0) { fail("mprotect: fork"); return; }
    if (pid == 0) {
        ((volatile unsigned char *)p)[0] = 99;   /* must SIGSEGV: read-only VMA */
        SYS1(SYS_exit, 0);                        /* only reached if the write didn't fault */
    }
    int status = 0;
    SYS4(SYS_wait4, pid, &status, 0, 0);
    /* This kernel doesn't deliver real Linux signals yet (Stage 4, see
     * docs/design/linux-compat.md): a fatal fault kills the task with
     * exit_code = 128+SIGSEGV, reported through wait4() as a plain exit
     * status (WIFSIGNALED's low-byte encoding doesn't apply). Accept either
     * that exit code or a real WIFSIGNALED(SIGSEGV) so this test still
     * passes once Stage 4 lands. */
    int termsig = status & 0x7f;
    int exitcode = (status >> 8) & 0xff;
    if (termsig == 11 || (termsig == 0 && exitcode == 128 + 11))
        ok("mprotect RW->R: child dies on write (SIGSEGV), parent survives");
    else
        fail("mprotect RW->R: child did not die as expected");
    if (((volatile unsigned char *)p)[0] != 42)
        fail("mprotect RW->R: parent's page was modified");
    SYS2(SYS_munmap, p, len);
}

static void test_munmap_middle(void)
{
    const u64 len = 3 * 4096;
    unsigned char *p = (unsigned char *)SYS6(SYS_mmap, 0, len, PROT_READ | PROT_WRITE,
                                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if ((i64)p < 0) { fail("munmap middle: mmap"); return; }
    p[0] = 1; p[4096] = 2; p[8192] = 3;
    if (SYS2(SYS_munmap, p + 4096, 4096) < 0) { fail("munmap middle: munmap"); return; }
    if (p[0] != 1 || p[8192] != 3)
        fail("munmap middle: surviving pages corrupted");
    else
        ok("munmap of the middle of a range leaves the outer pages intact");
    SYS2(SYS_munmap, p, 4096);
    SYS2(SYS_munmap, p + 8192, 4096);
}

static void test_brk(void)
{
    i64 b0 = SYS1(SYS_brk, 0);
    i64 b1 = SYS1(SYS_brk, b0 + 2 * 1024 * 1024);
    if (b1 < b0 + 2 * 1024 * 1024) { fail("brk growth"); return; }
    for (i64 off = 0; off < 2 * 1024 * 1024; off += 4096)
        ((volatile unsigned char *)b0)[off] = (unsigned char)(off >> 12);
    int bad = 0;
    for (i64 off = 0; off < 2 * 1024 * 1024; off += 4096)
        if (((volatile unsigned char *)b0)[off] != (unsigned char)(off >> 12)) { bad = 1; break; }
    if (bad)
        fail("brk growth: readback failed");
    else
        ok("brk growth (2 MiB, sparse touch)");
    SYS1(SYS_brk, b0);
}

void _start(void)
{
    kputs("vmtest-linux: starting\n");
    test_mmap_anon_sparse();
    test_file_mmap();
    test_mprotect_segv();
    test_munmap_middle();
    test_brk();
    if (failures) {
        kputs("vmtest-linux: "); kputnum(failures); kputs(" failure(s)\n");
        SYS1(SYS_exit_group, 1);
    }
    kputs("vmtest-linux ok\n");
    SYS1(SYS_exit_group, 0);
    __builtin_unreachable();
}

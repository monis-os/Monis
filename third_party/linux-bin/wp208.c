/* WP-208: Firefox syscall/proc tolerances + a 300-thread stress test.
 * Build: gcc -O2 -pthread -o wp208 wp208.c   (Debian 13, dynamic) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef MAP_DROPPABLE
#define MAP_DROPPABLE 0x08
#endif

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static atomic_int started, go;
static void *worker(void *a)
{
    atomic_fetch_add(&started, 1);
    while (!atomic_load(&go))
        sched_yield();
    return a;
}

static void threads300(void)
{
    enum { N = 300 };
    pthread_t t[N];
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256 * 1024);
    int made = 0;
    for (int i = 0; i < N; i++) {
        int e = pthread_create(&t[i], &at, worker, (void *)(long)i);
        if (e) { printf("pthread_create #%d: %s\n", i, strerror(e)); break; }
        made++;
    }
    for (int i = 0; i < 2000 && atomic_load(&started) < made; i++)
        usleep(5000);
    printf("threads: %d created, %d running\n", made, atomic_load(&started));
    atomic_store(&go, 1);
    int joined = 0;
    for (int i = 0; i < made; i++) {
        void *rv;
        if (!pthread_join(t[i], &rv) && rv == (void *)(long)i)
            joined++;
    }
    printf("threads: %d joined\n", joined);
    CHECK(made == N && joined == N, "300 thread test: made=%d joined=%d", made, joined);
}

static long slurp(const char *path, char *buf, size_t n)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    long r = read(fd, buf, n - 1);
    close(fd);
    if (r >= 0)
        buf[r] = 0;
    return r;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    char buf[4096];
    printf("wp208: start\n");

    void *d = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_DROPPABLE, -1, 0);
    CHECK(d != MAP_FAILED, "MAP_DROPPABLE errno=%d", errno);
    if (d != MAP_FAILED) { memset(d, 1, 1 << 20); printf("MAP_DROPPABLE ok\n"); }
    size_t big = 64UL << 30;
    char *r = mmap(NULL, big, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    CHECK(r != MAP_FAILED, "64GiB PROT_NONE errno=%d", errno);
    if (r != MAP_FAILED) {
        CHECK(mprotect(r + (1UL << 30), 1 << 20, PROT_READ | PROT_WRITE) == 0, "mprotect commit");
        r[(1UL << 30) + 12345] = 7;
        printf("64GiB PROT_NONE reservation + commit ok\n");
        CHECK(munmap(r, big) == 0, "munmap 64GiB");
    }

    errno = 0;
    long sr = syscall(SYS_seccomp, 1, 1, NULL);
    printf("seccomp -> %ld errno=%d\n", sr, errno);
    CHECK(sr == -1 && (errno == EINVAL || errno == ENOSYS || errno == EFAULT), "seccomp");
    errno = 0;
    sr = prctl(PR_SET_SECCOMP, 2, NULL);
    printf("prctl(PR_SET_SECCOMP) -> %ld errno=%d\n", sr, errno);
    CHECK(sr == -1, "PR_SET_SECCOMP");
    CHECK(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0, "NNP");
    errno = 0;
    sr = unshare(CLONE_NEWUSER);
    printf("unshare(NEWUSER) -> %ld errno=%d\n", sr, errno);
    CHECK(sr == -1 && (errno == EPERM || errno == EINVAL), "unshare");
    errno = 0;
    sr = syscall(SYS_clone, CLONE_NEWUSER | SIGCHLD, 0, 0, 0, 0);
    printf("clone(NEWUSER) -> %ld errno=%d\n", sr, errno);
    CHECK(sr == -1 && (errno == EPERM || errno == EINVAL), "clone newuser");
    errno = 0;
    sr = syscall(SYS_rseq, 0, 0, 0, 0);
    printf("rseq -> %ld errno=%d\n", sr, errno);
    errno = 0;
    sr = prctl(0x53564d41, 0, NULL, 0, "x");
    printf("PR_SET_VMA -> %ld errno=%d\n", sr, errno);
    errno = 0;
    sr = syscall(SYS_clone3, NULL, 0);
    printf("clone3(NULL) -> %ld errno=%d\n", sr, errno);

    cpu_set_t cs;
    CPU_ZERO(&cs);
    CHECK(sched_getaffinity(0, sizeof cs, &cs) == 0, "getaffinity");
    int n = CPU_COUNT(&cs);
    long l = slurp("/sys/devices/system/cpu/online", buf, sizeof buf);
    printf("affinity cpus=%d, /sys/devices/system/cpu/online=%.*s", n, l > 0 ? (int)l : 4, l > 0 ? buf : "(none)\n");
    CHECK(l > 0 && n == 1 && buf[0] == '0', "cpu count vs online");
    l = slurp("/proc/cpuinfo", buf, sizeof buf);
    CHECK(l > 50 && strstr(buf, "processor") && strstr(buf, "model name"), "cpuinfo");
    l = slurp("/proc/meminfo", buf, sizeof buf);
    CHECK(l > 50 && strstr(buf, "MemTotal:"), "meminfo");
    printf("meminfo: %.40s\n", buf);
    l = slurp("/proc/self/status", buf, sizeof buf);
    CHECK(l > 50 && strstr(buf, "Threads:") && strstr(buf, "VmRSS:"), "self/status");
    printf("/proc/self/status: %ld bytes\n", l);

    pid_t pid;
    char *av[] = { "busybox", "echo", "posix_spawn ok", NULL };
    int e = posix_spawn(&pid, "/linux/bin/busybox", NULL, NULL, av, environ);
    int st = 0;
    if (!e)
        waitpid(pid, &st, 0);
    CHECK(!e && WIFEXITED(st) && WEXITSTATUS(st) == 0, "posix_spawn e=%d st=%d", e, st);

    threads300();
    printf(fails ? "wp208: %d FAILURES\n" : "wp208: ALL OK (%d)\n", fails);
    return fails != 0;
}

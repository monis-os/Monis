/* prof: the kernel profiler front end (WP-242).
 *   prof start   reset the counters and start sampling
 *   prof stop    stop sampling and print the report
 *   prof         print the report (live, or frozen by `prof stop`)
 * The kernel accounts kernel time exactly (syscalls, faults, IRQs, USB, page cache) and samples RIPs
 * from the timer tick; kernel RIPs are symbolised here against /etc/ksyms (nm of monis.elf). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#define MAXSYM 12000

struct sym { unsigned long addr; const char *name; };
static struct sym syms[MAXSYM];
static int nsyms;

struct agg { const char *name; unsigned cnt; };
static struct agg aggs[64];
static int nagg;

struct tsk { int pid; char name[20]; unsigned user, kern, idle; };
static struct tsk tasks[48];
static int ntasks;

static char *slurp(const char *path, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NULL;
    char *buf = malloc(cap + 1);
    size_t n = 0;
    ssize_t r;
    while (buf && n < cap && (r = read(fd, buf + n, cap - n)) > 0)
        n += (size_t)r;
    close(fd);
    if (!buf)
        return NULL;
    buf[n] = 0;
    return buf;
}

static void load_syms(void)
{
    char *t = slurp("/etc/ksyms", 1 << 20);
    if (!t)
        return;
    char *p = t;
    while (*p && nsyms < MAXSYM) {
        char *e = p;
        syms[nsyms].addr = strtoul(p, &e, 16);
        while (*e == ' ')
            e++;
        syms[nsyms].name = e;
        char *nl = strchr(e, '\n');
        if (nl)
            *nl = 0;
        nsyms++;
        if (!nl)
            break;
        p = nl + 1;
    }
}

static const char *lookup(unsigned long a)
{
    int lo = 0, hi = nsyms - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (syms[mid].addr <= a) { best = mid; lo = mid + 1; } else hi = mid - 1;
    }
    return best >= 0 ? syms[best].name : "?";
}

static void add_k(unsigned long rip, unsigned cnt)
{
    const char *n = lookup(rip);
    for (int i = 0; i < nagg; i++)
        if (!strcmp(aggs[i].name, n)) { aggs[i].cnt += cnt; return; }
    if (nagg < 64) { aggs[nagg].name = n; aggs[nagg].cnt = cnt; nagg++; }
}

static void show(const char *path)
{
    char *t = slurp(path, 16384);
    if (t) {
        fputs(t, stdout);
        free(t);
    }
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "start")) {
        show("/proc/profile.start");
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "stop"))
        show("/proc/profile.stop");
    char *t = slurp("/proc/profile", 16384);
    if (!t) {
        printf("prof: cannot read /proc/profile\n");
        return 1;
    }
    load_syms();
    unsigned total = 0, su = 0, sk = 0, si = 0;
    char *line = t;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = 0;
        if (line[0] == 'S' && line[1] == ' ') {
            sscanf(line, "S total %u user %u kern %u idle %u", &total, &su, &sk, &si);
        } else if (line[0] == 'T' && line[1] == ' ' && ntasks < 48) {
            struct tsk *k = &tasks[ntasks];
            if (sscanf(line, "T %d %19s %u %u %u", &k->pid, k->name, &k->user, &k->kern, &k->idle) == 5)
                ntasks++;
        } else if (line[0] == 'K' && line[1] == ' ') {
            char *e;
            unsigned long rip = strtoul(line + 2, &e, 16);
            add_k(rip, (unsigned)strtoul(e, NULL, 10));
        } else {
            puts(line);
        }
        line = nl ? nl + 1 : NULL;
    }
    printf("\nsamples (1 kHz timer): %u  user %u  idle %u  in kernel %u\n", total, su, si, sk);
    printf("tasks by samples (user kern idle):\n");
    for (int pass = 0; pass < 8; pass++) {
        int bi = -1;
        unsigned bv = 0;
        for (int i = 0; i < ntasks; i++) {
            unsigned v = tasks[i].user + tasks[i].kern;
            if (v > bv) { bv = v; bi = i; }
        }
        if (bi < 0)
            break;
        printf("  %-16s pid %-4d %6u %6u %6u\n", tasks[bi].name, tasks[bi].pid, tasks[bi].user, tasks[bi].kern, tasks[bi].idle);
        tasks[bi].user = tasks[bi].kern = 0;
    }
    printf("top kernel functions (RIPs seen by the sampler; the kernel runs with interrupts off,\n"
           "so most kernel time is in the syscall / fault / usb / pagecache lines above):\n");
    for (int pass = 0; pass < 15; pass++) {
        int bi = -1;
        unsigned bv = 0;
        for (int i = 0; i < nagg; i++)
            if (aggs[i].cnt > bv) { bv = aggs[i].cnt; bi = i; }
        if (bi < 0)
            break;
        printf("  %6u  %s\n", bv, aggs[bi].name);
        aggs[bi].cnt = 0;
    }
    return 0;
}

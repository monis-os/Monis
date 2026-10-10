/* top: a live view of the running processes, refreshed every second. q quits. */
#include <stdio.h>
#include <monis/i18n.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <unistd.h>
#include <monis.h>

#define MAXP 64

struct row {
    struct procinfo p;
    unsigned pct10;                     /* CPU usage in tenths of a percent */
};

static const char *state_name(uint32_t s)
{
    switch (s) {
    case PROC_RUNNING:  return "\x1b[1;32mrunning \x1b[0m";
    case PROC_READY:    return "\x1b[32mready   \x1b[0m";
    case PROC_SLEEPING: return T("sleeping");
    default:            return "\x1b[31mzombie  \x1b[0m";
    }
}

static int by_cpu(const void *a, const void *b)
{
    const struct row *x = a, *y = b;
    if (x->pct10 != y->pct10)
        return y->pct10 > x->pct10 ? 1 : -1;
    return x->p.pid - y->p.pid;
}

int main(void)
{
    static struct procinfo cur[MAXP];
    static struct row rows[MAXP];
    static uint64_t prev_cpu[MAXP];
    static int prev_pid[MAXP];
    int nprev = 0;
    bool first = true;
    int64_t prev_t = uptime_ms();

    int saved = tty_getmode();
    tty_setmode(TTY_NONBLOCK);
    printf("\x1b[?25l\x1b[2J");

    for (;;) {
        int n = proclist(cur, MAXP);
        if (n < 0)
            n = 0;
        int64_t now = uptime_ms();
        int64_t dt = now - prev_t;
        if (dt <= 0)
            dt = 1;

        for (int i = 0; i < n; i++) {
            uint64_t before = cur[i].cpu_ms;
            for (int j = 0; j < nprev; j++)
                if (prev_pid[j] == cur[i].pid)
                    before = prev_cpu[j];
            uint64_t used = cur[i].cpu_ms - before;
            unsigned pct = first ? 0 : (unsigned)(used * 1000 / (uint64_t)dt);
            rows[i].p = cur[i];
            rows[i].pct10 = pct > 1000 ? 1000 : pct;
        }
        for (int i = 0; i < n; i++) {
            prev_pid[i] = cur[i].pid;
            prev_cpu[i] = cur[i].cpu_ms;
        }
        nprev = n;
        prev_t = now;
        qsort(rows, (size_t)n, sizeof rows[0], by_cpu);

        struct sysinfo si;
        sysinfo(&si);
        uint64_t up = si.uptime_ms / 1000;
        uint64_t used_mb = (si.total_ram - si.free_ram) >> 20;
        printf("\x1b[H\x1b[1;36mtop\x1b[0m - up %lu:%02lu:%02lu, %u tasks, memory %lu/%lu MiB used, "
               "kernel heap %lu KiB\x1b[K\n",
               (unsigned long)(up / 3600), (unsigned long)(up / 60 % 60), (unsigned long)(up % 60),
               si.nprocs, (unsigned long)used_mb, (unsigned long)(si.total_ram >> 20),
               (unsigned long)(si.kernel_heap >> 10));
        printf("CPU: %s\x1b[K\n\x1b[K\n", si.cpu_brand);
        printf("\x1b[7m  PID  PPID STATE      MEM(K)   CPU%%      TIME  COMMAND                      \x1b[0m\n");
        int shown = 0;
        for (int i = 0; i < n && shown < 17; i++, shown++) {
            struct procinfo *p = &rows[i].p;
            unsigned long t = (unsigned long)p->cpu_ms;
            printf("%5d %5d %s %8lu %4u.%u %5lu:%02lu.%02lu  %s%s\x1b[K\n",
                   p->pid, p->ppid, state_name(p->state), (unsigned long)(p->mem >> 10),
                   rows[i].pct10 / 10, rows[i].pct10 % 10,
                   t / 60000, t / 1000 % 60, t / 10 % 100,
                   p->name, p->pid == 0 ? N_(" (idle)") : "");
        }
        printf("\x1b[J\x1b[24;1H\x1b[7m %s \x1b[0m", T("q: quit"));
        fflush(stdout);
        first = false;

        for (int k = 0; k < 10; k++) {
            char c;
            if (read(0, &c, 1) == 1 && (c == 'q' || c == 'Q' || c == 3)) {
                tty_setmode(saved);
                printf("\x1b[?25h\x1b[2J\x1b[H");
                return 0;
            }
            msleep(100);
        }
    }
}

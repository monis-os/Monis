#define _GNU_SOURCE
/* WP-231: cross-thread wakeup tests for the Linux layer (eventfd/pipe/condvar/timerfd/epoll).
 * build: gcc -static -O2 -o thrtest thrtest.c -lpthread.  Prints "thrtest: <name> ok|FAIL" per case. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

static long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000 + t.tv_nsec / 1000000; }
static int efd, pfd[2];
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int flag;

static void *writer(void *a)
{
    int kind = (int)(long)a;
    usleep(200000);
    uint64_t one = 1;
    if (kind == 0) write(efd, &one, 8);
    else if (kind == 1) write(pfd[1], "x", 1);
    else if (kind == 2) { pthread_mutex_lock(&mu); flag = 1; pthread_cond_signal(&cv); pthread_mutex_unlock(&mu); }
    else if (kind == 3) { write(efd, &one, 8); }
    return 0;
}

static void report(const char *name, long t0, int ok)
{
    long dt = now_ms() - t0;
    printf("thrtest: %s %s (%ld ms)\n", name, ok && dt < 1000 ? "ok" : "FAIL", dt);
    fflush(stdout);
}

int main(void)
{
    pthread_t th;
    efd = eventfd(0, 0);
    pipe(pfd);
    long t0;
    struct pollfd p = { efd, POLLIN, 0 };

    t0 = now_ms(); pthread_create(&th, 0, writer, (void *)0);
    int r = poll(&p, 1, 5000); pthread_join(th, 0);
    report("eventfd wakes poll", t0, r == 1);

    uint64_t v; read(efd, &v, 8);
    t0 = now_ms(); pthread_create(&th, 0, writer, (void *)0);
    struct timespec ts = { 5, 0 };
    p.revents = 0; r = ppoll(&p, 1, &ts, 0); pthread_join(th, 0);
    report("eventfd wakes ppoll", t0, r == 1);
    read(efd, &v, 8);

    struct pollfd q = { pfd[0], POLLIN, 0 };
    t0 = now_ms(); pthread_create(&th, 0, writer, (void *)1);
    r = poll(&q, 1, 5000); pthread_join(th, 0);
    report("pipe wakes poll", t0, r == 1);
    char c; read(pfd[0], &c, 1);

    t0 = now_ms(); pthread_create(&th, 0, writer, (void *)2);
    pthread_mutex_lock(&mu); while (!flag) pthread_cond_wait(&cv, &mu); pthread_mutex_unlock(&mu);
    pthread_join(th, 0);
    report("condvar wake", t0, flag);

    int tf = timerfd_create(CLOCK_MONOTONIC, 0);
    struct itimerspec its = { {0, 0}, {0, 200000000} };
    timerfd_settime(tf, 0, &its, 0);
    struct pollfd tp = { tf, POLLIN, 0 };
    t0 = now_ms(); r = poll(&tp, 1, 5000);
    report("timerfd", t0, r == 1);

    int ep = epoll_create1(0);
    struct epoll_event ev = { EPOLLIN, { .fd = efd } }, out[2];
    epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev);
    t0 = now_ms(); pthread_create(&th, 0, writer, (void *)3);
    r = epoll_wait(ep, out, 2, 5000); pthread_join(th, 0);
    report("eventfd wakes epoll_wait (level)", t0, r == 1);
    r = epoll_wait(ep, out, 2, 0);
    printf("thrtest: level re-report %s\n", r == 1 ? "ok" : "FAIL");
    read(efd, &v, 8);
    r = epoll_wait(ep, out, 2, 0);
    printf("thrtest: drained %s\n", r == 0 ? "ok" : "FAIL");
    ev.events = EPOLLIN | EPOLLET; epoll_ctl(ep, EPOLL_CTL_MOD, efd, &ev);
    v = 1; write(efd, &v, 8);
    r = epoll_wait(ep, out, 2, 0); int r2 = epoll_wait(ep, out, 2, 0);
    printf("thrtest: edge-triggered %s\n", r == 1 && r2 == 0 ? "ok" : "FAIL");
    printf("thrtest: done\n");
    return 0;
}

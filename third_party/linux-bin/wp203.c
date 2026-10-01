/* WP-203 kernel-plumbing test: dynamic glibc; build: gcc -O1 -pthread -o wp203 wp203.c
 * usage: wp203 poll|epoll|unix|shm|misc. Results go to stdout and /dev/kmsg (serial log). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <pthread.h>
#include <time.h>
#include <stdint.h>
#include <sys/select.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

static int kmsg = -1;
static int fails;
static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void out(const char *fmt, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b - 1, fmt, ap);
    va_end(ap);
    b[n++] = '\n';
    write(1, b, n);
    if (kmsg >= 0)
        write(kmsg, b, n);
}
#define CHECK(c, ...) do { if (c) out("PASS " __VA_ARGS__); else { out("FAIL " __VA_ARGS__); fails++; } } while (0)

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int pfd[2];
static void *writer(void *a)
{
    usleep((long)a * 1000);
    write(pfd[1], "x", 1);
    return NULL;
}
static volatile int got_alrm;
static void on_alrm(int s) { got_alrm = 1; }

static void t_poll(void)
{
    pipe(pfd);
    struct pollfd p = { pfd[0], POLLIN, 0 };
    long t0 = now_ms();
    int r = poll(&p, 1, 150);
    long dt = now_ms() - t0;
    CHECK(r == 0 && dt >= 120 && dt < 400, "poll pipe timeout r=%d dt=%ld", r, dt);

    pthread_t th;
    pthread_create(&th, NULL, writer, (void *)120);
    t0 = now_ms();
    r = poll(&p, 1, 3000);
    dt = now_ms() - t0;
    CHECK(r == 1 && (p.revents & POLLIN) && dt >= 90 && dt < 1000, "poll woken by writer thread r=%d rev=%x dt=%ld", r, p.revents, dt);
    pthread_join(th, NULL);
    char c;
    read(pfd[0], &c, 1);

    struct pollfd w = { pfd[1], POLLOUT, 0 };
    r = poll(&w, 1, 0);
    CHECK(r == 1 && (w.revents & POLLOUT), "poll pipe write end POLLOUT r=%d", r);

    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(pfd[0], &rs);
    struct timeval tv = { 0, 100000 };
    t0 = now_ms();
    r = select(pfd[0] + 1, &rs, NULL, NULL, &tv);
    dt = now_ms() - t0;
    CHECK(r == 0 && dt >= 80 && dt < 500, "select timeout r=%d dt=%ld", r, dt);
    write(pfd[1], "y", 1);
    FD_ZERO(&rs);
    FD_SET(pfd[0], &rs);
    r = select(pfd[0] + 1, &rs, NULL, NULL, NULL);
    CHECK(r == 1 && FD_ISSET(pfd[0], &rs), "select ready r=%d", r);
    read(pfd[0], &c, 1);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_alrm;
    sigaction(SIGALRM, &sa, NULL);
    alarm(1);
    t0 = now_ms();
    r = poll(&p, 1, 5000);
    dt = now_ms() - t0;
    CHECK(r == -1 && errno == EINTR && got_alrm && dt < 3000, "poll EINTR on SIGALRM r=%d errno=%d dt=%ld", r, errno, dt);

    struct timespec ts = { 0, 100000000 };
    r = ppoll(&p, 1, &ts, NULL);
    CHECK(r == 0, "ppoll timeout r=%d", r);

    close(pfd[1]);
    r = poll(&p, 1, 1000);
    CHECK(r == 1 && (p.revents & POLLHUP), "poll POLLHUP after writer close rev=%x", p.revents);

    struct pollfd bad = { 77, POLLIN, 0 };
    r = poll(&bad, 1, 0);
    CHECK(r == 1 && (bad.revents & POLLNVAL), "poll POLLNVAL");

    struct pollfd tp = { 0, POLLIN, 0 };
    t0 = now_ms();
    r = poll(&tp, 1, 300);
    dt = now_ms() - t0;
    out("INFO poll on tty fd0: r=%d rev=%x dt=%ld (tty idle: expect 0 after ~300ms)", r, tp.revents, dt);
    CHECK(r == 0 && dt >= 250, "poll on idle tty times out");
    struct pollfd to = { 1, POLLOUT, 0 };
    r = poll(&to, 1, 0);
    CHECK(r == 1 && (to.revents & POLLOUT), "poll tty POLLOUT");
}

static void *evwriter(void *a)
{
    int efd = (int)(long)a;
    usleep(80000);
    uint64_t v = 5;
    write(efd, &v, 8);
    usleep(80000);
    write(pfd[1], "p", 1);
    return NULL;
}

static void t_epoll(void)
{
    pipe(pfd);
    int ep = epoll_create1(EPOLL_CLOEXEC);
    int efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    CHECK(ep >= 0 && efd >= 0 && tfd >= 0, "epoll/eventfd/timerfd created %d %d %d", ep, efd, tfd);
    struct epoll_event ev;
    ev.events = EPOLLIN; ev.data.u32 = 1; epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev);
    ev.events = EPOLLIN; ev.data.u32 = 2; epoll_ctl(ep, EPOLL_CTL_ADD, tfd, &ev);
    ev.events = EPOLLIN | EPOLLET; ev.data.u32 = 3; epoll_ctl(ep, EPOLL_CTL_ADD, pfd[0], &ev);
    struct itimerspec its = { { 0, 50000000 }, { 0, 50000000 } };
    timerfd_settime(tfd, 0, &its, NULL);
    pthread_t th;
    pthread_create(&th, NULL, evwriter, (void *)(long)efd);
    int tick = 0, gotev = 0, gotpipe = 0;
    long t0 = now_ms();
    while ((!gotev || !gotpipe || tick < 4) && now_ms() - t0 < 5000) {
        struct epoll_event e[4];
        int n = epoll_wait(ep, e, 4, 1000);
        for (int i = 0; i < n; i++) {
            if (e[i].data.u32 == 2) {
                uint64_t x;
                if (read(tfd, &x, 8) == 8) tick += (int)x;
            } else if (e[i].data.u32 == 1) {
                uint64_t x;
                if (read(efd, &x, 8) == 8) { gotev = (int)x; }
            } else if (e[i].data.u32 == 3) {
                char c;
                read(pfd[0], &c, 1);
                gotpipe++;
            }
        }
    }
    pthread_join(th, NULL);
    CHECK(tick >= 4 && gotev == 5 && gotpipe == 1, "epoll loop: timer ticks=%d eventfd=%d pipe=%d (%ldms)", tick, gotev, gotpipe, now_ms() - t0);

    /* edge-triggered: a second wait without new data must not report */
    write(pfd[1], "ab", 2);
    struct epoll_event e[4];
    int n1 = epoll_wait(ep, e, 4, 200);
    int got3 = 0;
    for (int i = 0; i < n1; i++) if (e[i].data.u32 == 3) got3++;
    char buf[8];
    read(pfd[0], buf, 1);   /* partial read: still readable, but no new edge */
    int n2 = epoll_wait(ep, e, 4, 100);
    int got3b = 0;
    for (int i = 0; i < n2; i++) if (e[i].data.u32 == 3) got3b++;
    CHECK(got3 == 1 && got3b == 0, "EPOLLET reports once (%d then %d)", got3, got3b);
    read(pfd[0], buf, 1);

    /* oneshot + semaphore eventfd */
    int se = eventfd(3, EFD_SEMAPHORE);
    int ep2 = epoll_create(1);
    ev.events = EPOLLIN | EPOLLONESHOT; ev.data.u32 = 9; epoll_ctl(ep2, EPOLL_CTL_ADD, se, &ev);
    int a = epoll_wait(ep2, e, 4, 100), b = epoll_wait(ep2, e, 4, 100);
    uint64_t x = 0;
    read(se, &x, 8);
    CHECK(a == 1 && b == 0 && x == 1, "EPOLLONESHOT %d,%d, semaphore read=%llu", a, b, (unsigned long long)x);
    ev.events = EPOLLIN | EPOLLONESHOT; ev.data.u32 = 9; epoll_ctl(ep2, EPOLL_CTL_MOD, se, &ev);
    CHECK(epoll_wait(ep2, e, 4, 100) == 1, "EPOLL_CTL_MOD re-arms oneshot");
    /* close() drops the registration */
    close(se);
    CHECK(epoll_wait(ep2, e, 4, 50) == 0, "closed fd leaves epoll set");
    /* EINTR from epoll_wait */
    got_alrm = 0;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_alrm;
    sigaction(SIGALRM, &sa, NULL);
    alarm(1);
    struct epoll_event e3[1];
    int r = epoll_wait(ep2, e3, 1, 5000);
    CHECK(r == -1 && errno == EINTR, "epoll_wait EINTR r=%d", r);
}

/*@@UNIX@@*/
/*@@SHM@@*/
/*@@MISC@@*/

int main(int argc, char **argv)
{
    kmsg = open("/dev/kmsg", O_WRONLY);
    const char *t = argc > 1 ? argv[1] : "all";
    out("wp203 %s start", t);
    if (!strcmp(t, "poll") || !strcmp(t, "all")) t_poll();
    if (!strcmp(t, "epoll") || !strcmp(t, "all")) t_epoll();
/*@@MAIN@@*/
    out("wp203 %s done fails=%d", t, fails);
    return fails != 0;
}

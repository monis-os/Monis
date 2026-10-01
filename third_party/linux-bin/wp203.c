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

static int send_fd(int s, int fd, const char *msg)
{
    struct iovec iv = { (void *)msg, strlen(msg) };
    char cb[CMSG_SPACE(sizeof(int))];
    memset(cb, 0, sizeof cb);
    struct msghdr mh;
    memset(&mh, 0, sizeof mh);
    mh.msg_iov = &iv; mh.msg_iovlen = 1;
    mh.msg_control = cb; mh.msg_controllen = sizeof cb;
    struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
    c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof(int));
    return (int)sendmsg(s, &mh, 0);
}

static int recv_fd(int s, char *buf, size_t n, int *fdout)
{
    struct iovec iv = { buf, n };
    char cb[CMSG_SPACE(sizeof(int) * 4)];
    struct msghdr mh;
    memset(&mh, 0, sizeof mh);
    mh.msg_iov = &iv; mh.msg_iovlen = 1;
    mh.msg_control = cb; mh.msg_controllen = sizeof cb;
    int r = (int)recvmsg(s, &mh, MSG_CMSG_CLOEXEC);
    *fdout = -1;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
            memcpy(fdout, CMSG_DATA(c), sizeof(int));
    return r;
}

static void t_unix(void)
{
    int sv[2];
    int r = socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv);
    CHECK(r == 0, "socketpair stream");
    write(sv[0], "hello", 5);
    char b[32];
    r = (int)read(sv[1], b, sizeof b);
    CHECK(r == 5 && !memcmp(b, "hello", 5), "socketpair read/write r=%d", r);
    struct pollfd pp = { sv[1], POLLIN | POLLOUT, 0 };
    r = poll(&pp, 1, 0);
    CHECK(r == 1 && pp.revents == POLLOUT, "unix poll writable only rev=%x", pp.revents);
    shutdown(sv[0], SHUT_WR);
    r = (int)read(sv[1], b, sizeof b);
    CHECK(r == 0, "shutdown(WR) -> EOF r=%d", r);
    close(sv[0]); close(sv[1]);

    r = socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv);
    send(sv[0], "abc", 3, 0);
    send(sv[0], "defg", 4, 0);
    int r1 = (int)recv(sv[1], b, sizeof b, 0), r2 = (int)recv(sv[1], b, sizeof b, 0);
    CHECK(r1 == 3 && r2 == 4, "seqpacket boundaries %d,%d", r1, r2);
    r = (int)recv(sv[1], b, sizeof b, MSG_DONTWAIT);
    CHECK(r == -1 && errno == EAGAIN, "recv MSG_DONTWAIT EAGAIN");
    close(sv[0]);
    r = (int)recv(sv[1], b, sizeof b, 0);
    CHECK(r == 0, "seqpacket EOF after peer close");
    close(sv[1]);

    const char *path = "/tmp/wp203.sock";
    unlink(path);
    int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strcpy(sa.sun_path, path);
    r = bind(ls, (struct sockaddr *)&sa, sizeof sa);
    CHECK(r == 0, "bind %s r=%d errno=%d", path, r, errno);
    struct stat st;
    r = stat(path, &st);
    CHECK(r == 0 && S_ISSOCK(st.st_mode), "stat shows socket inode mode=%o", st.st_mode);
    r = listen(ls, 4);
    struct sockaddr_un gn;
    socklen_t gl = sizeof gn;
    memset(&gn, 0, sizeof gn);
    r = getsockname(ls, (struct sockaddr *)&gn, &gl);
    CHECK(r == 0 && !strcmp(gn.sun_path, path), "getsockname '%s'", gn.sun_path);
    r = accept4(ls, NULL, NULL, SOCK_CLOEXEC);
    CHECK(r == -1 && errno == EAGAIN, "accept4 nonblock EAGAIN");
    unlink("/tmp/wp203.out");
    pid_t pid = fork();
    if (pid == 0) {
        int c = socket(AF_UNIX, SOCK_STREAM, 0);
        if (connect(c, (struct sockaddr *)&sa, sizeof sa) != 0) _exit(10);
        int fd = -1;
        char m[16];
        int n = recv_fd(c, m, sizeof m, &fd);
        if (n <= 0 || fd < 0) _exit(11);
        const char *txt = "written by client via passed fd\n";
        write(fd, txt, strlen(txt));
        close(fd);
        write(c, "done", 4);
        _exit(0);
    }
    struct pollfd lp = { ls, POLLIN, 0 };
    r = poll(&lp, 1, 5000);
    CHECK(r == 1 && (lp.revents & POLLIN), "poll listening socket POLLIN after connect");
    int cs = accept4(ls, NULL, NULL, 0);
    CHECK(cs >= 0, "accept4 -> %d", cs);
    struct { int pid, uid, gid; } cr = { 0, 0, 0 };
    socklen_t cl = sizeof cr;
    r = getsockopt(cs, SOL_SOCKET, SO_PEERCRED, &cr, &cl);
    CHECK(r == 0 && cr.pid == pid, "SO_PEERCRED pid=%d (child %d)", cr.pid, pid);
    int of = open("/tmp/wp203.out", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    r = send_fd(cs, of, "fd");
    close(of);
    CHECK(r == 2, "sendmsg SCM_RIGHTS r=%d", r);
    r = (int)read(cs, b, sizeof b);
    CHECK(r == 4 && !memcmp(b, "done", 4), "client finished r=%d", r);
    int status = -1;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "client exit status %d", status);
    int rf = open("/tmp/wp203.out", O_RDONLY);
    char fb[64] = { 0 };
    read(rf, fb, sizeof fb - 1);
    close(rf);
    CHECK(!strcmp(fb, "written by client via passed fd\n"), "file written through passed fd: '%.32s'", fb);
    r = (int)read(cs, b, sizeof b);
    CHECK(r == 0, "server sees EOF after client exit r=%d", r);
    close(cs);
    close(ls);
    unlink(path);
    int c2 = socket(AF_UNIX, SOCK_STREAM, 0);
    r = connect(c2, (struct sockaddr *)&sa, sizeof sa);
    CHECK(r == -1 && errno == ENOENT, "connect after unlink ENOENT (errno %d)", errno);
}


/*@@SHM@@*/
/*@@MISC@@*/

int main(int argc, char **argv)
{
    kmsg = open("/dev/kmsg", O_WRONLY);
    const char *t = argc > 1 ? argv[1] : "all";
    out("wp203 %s start", t);
    if (!strcmp(t, "poll") || !strcmp(t, "all")) t_poll();
    if (!strcmp(t, "epoll") || !strcmp(t, "all")) t_epoll();
    if (!strcmp(t, "unix") || !strcmp(t, "all")) t_unix();
/*@@MAIN@@*/
    out("wp203 %s done fails=%d", t, fails);
    return fails != 0;
}

/* WP-208: AF_INET sockets from a Linux (glibc, dynamic) program on Monis.
 * getaddrinfo (resolv.conf/hosts/nsswitch) -> TCP connect -> HTTP GET; then a
 * non-blocking connect + poll + SO_ERROR variant, an epoll variant, refused
 * connections, UDP, socket option tolerances, AF_INET6/AF_NETLINK failures.
 * Build: gcc -O2 -o nettest nettest.c   (Debian 13, dynamic) */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int resolve(const char *host, struct sockaddr_in *out)
{
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int e = getaddrinfo(host, "80", &hints, &res);
    if (e) {
        printf("getaddrinfo(%s): %s\n", host, gai_strerror(e));
        return -1;
    }
    memcpy(out, res->ai_addr, sizeof *out);
    freeaddrinfo(res);
    char b[32];
    printf("resolved %s -> %s\n", host, inet_ntop(AF_INET, &out->sin_addr, b, sizeof b));
    return 0;
}

static void http_get(int fd, const char *host)
{
    char req[256], buf[2048];
    int n = snprintf(req, sizeof req, "GET / HTTP/1.1\r\nHost: %s\r\nConnection: close\r\nUser-Agent: monis-nettest\r\n\r\n", host);
    CHECK(send(fd, req, n, 0) == n, "send: %s", strerror(errno));
    int got = 0;
    ssize_t r;
    while (got < (int)sizeof buf - 1 && (r = recv(fd, buf + got, sizeof buf - 1 - got, 0)) > 0)
        got += (int)r;
    buf[got] = 0;
    char *nl = strstr(buf, "\r\n");
    if (nl)
        *nl = 0;
    printf("HTTP status line: %s (%d bytes read)\n", got ? buf : "(none)", got);
    CHECK(got > 12 && !strncmp(buf, "HTTP/1.", 7), "no HTTP response");
}

static void test_blocking(const char *host)
{
    struct sockaddr_in sa;
    if (resolve(host, &sa)) { fails++; return; }
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    CHECK(fd >= 0, "socket");
    int one = 1;
    CHECK(setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one) == 0, "TCP_NODELAY");
    CHECK(setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one) == 0, "SO_KEEPALIVE");
    CHECK(connect(fd, (void *)&sa, sizeof sa) == 0, "connect: %s", strerror(errno));
    struct sockaddr_in loc, peer;
    socklen_t l = sizeof loc, l2 = sizeof peer;
    CHECK(getsockname(fd, (void *)&loc, &l) == 0 && loc.sin_port && loc.sin_addr.s_addr, "getsockname");
    CHECK(getpeername(fd, (void *)&peer, &l2) == 0 && peer.sin_port == htons(80), "getpeername");
    char b[32];
    printf("blocking: local %s:%u\n", inet_ntop(AF_INET, &loc.sin_addr, b, sizeof b), ntohs(loc.sin_port));
    http_get(fd, host);
    close(fd);
}

static void test_nonblocking(const char *host)
{
    struct sockaddr_in sa;
    if (resolve(host, &sa)) { fails++; return; }
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    CHECK(fd >= 0, "socket");
    int r = connect(fd, (void *)&sa, sizeof sa);
    CHECK(r == -1 && errno == EINPROGRESS, "nb connect r=%d errno=%d", r, errno);
    struct pollfd p = { fd, POLLOUT, 0 };
    int pr = poll(&p, 1, 15000);
    CHECK(pr == 1 && (p.revents & POLLOUT), "poll connect pr=%d revents=%x", pr, p.revents);
    int soerr = -1;
    socklen_t sl = sizeof soerr;
    CHECK(getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && soerr == 0, "SO_ERROR=%d", soerr);
    printf("nonblocking connect: EINPROGRESS then POLLOUT, SO_ERROR=%d\n", soerr);
    char req[128];
    int n = snprintf(req, sizeof req, "GET / HTTP/1.0\r\nHost: %s\r\n\r\n", host);
    CHECK(send(fd, req, n, MSG_NOSIGNAL) == n, "send");
    char buf[1024];
    r = recv(fd, buf, sizeof buf, 0);
    CHECK(r == -1 && (errno == EAGAIN || r > 0), "immediate nb recv r=%d", r);
    int total = 0, avail = 0;
    for (int i = 0; i < 100; i++) {
        p.events = POLLIN;
        p.revents = 0;
        pr = poll(&p, 1, 15000);
        if (pr <= 0) break;
        if (ioctl(fd, FIONREAD, &avail) == 0 && i == 0)
            CHECK(avail > 0 || (p.revents & POLLHUP), "FIONREAD=%d", avail);
        r = recv(fd, buf, sizeof buf - 1, 0);
        if (r > 0) { if (!total) { buf[r] = 0; char *nl = strstr(buf, "\r\n"); if (nl) *nl = 0; printf("nb status line: %s\n", buf); } total += r; continue; }
        if (r == 0) break;
        if (errno != EAGAIN) break;
    }
    CHECK(total > 12, "nb total=%d", total);
    p.events = POLLIN;
    pr = poll(&p, 1, 1000);
    CHECK(pr == 1 && (p.revents & (POLLIN | POLLHUP | POLLRDHUP)), "eof readiness revents=%x", p.revents);
    close(fd);
}

static void test_epoll(const char *host)
{
    struct sockaddr_in sa;
    if (resolve(host, &sa)) { fails++; return; }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    int ep = epoll_create1(0);
    struct epoll_event ev = { .events = EPOLLOUT | EPOLLIN, .data.fd = fd }, out[2];
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) == 0, "epoll_ctl");
    int r = connect(fd, (void *)&sa, sizeof sa);
    CHECK(r == -1 && errno == EINPROGRESS, "connect r=%d", r);
    int n = epoll_wait(ep, out, 2, 15000);
    CHECK(n == 1 && (out[0].events & EPOLLOUT), "epoll connect n=%d ev=%x", n, n > 0 ? out[0].events : 0);
    const char *rq = "GET / HTTP/1.0\r\n\r\n";
    send(fd, rq, strlen(rq), 0);
    ev.events = EPOLLIN;
    epoll_ctl(ep, EPOLL_CTL_MOD, fd, &ev);
    n = epoll_wait(ep, out, 2, 15000);
    CHECK(n == 1 && (out[0].events & EPOLLIN), "epoll in n=%d", n);
    char buf[64];
    r = recv(fd, buf, sizeof buf, MSG_PEEK);
    int r2 = recv(fd, buf, sizeof buf, 0);
    CHECK(r > 0 && r == r2, "peek %d read %d", r, r2);
    printf("epoll: connect OUT, data IN ok\n");
    close(ep);
    close(fd);
}

static void test_refused(void)
{
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(1) };
    inet_pton(AF_INET, "10.0.2.2", &sa.sin_addr);
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    int r = connect(fd, (void *)&sa, sizeof sa);
    CHECK(r == -1 && errno == EINPROGRESS, "connect r=%d", r);
    struct pollfd p = { fd, POLLOUT, 0 };
    int pr = poll(&p, 1, 15000);
    int soerr = 0;
    socklen_t sl = sizeof soerr;
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl);
    printf("refused: poll=%d revents=%x SO_ERROR=%d (%s)\n", pr, p.revents, soerr, strerror(soerr));
    CHECK(pr == 1 && (p.revents & (POLLERR | POLLHUP)) && soerr == ECONNREFUSED, "refused semantics");
    close(fd);
}

static void test_udp(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    CHECK(fd >= 0, "udp socket");
    struct sockaddr_in any = { .sin_family = AF_INET };
    CHECK(bind(fd, (void *)&any, sizeof any) == 0, "bind 0.0.0.0:0");
    struct sockaddr_in dns = { .sin_family = AF_INET, .sin_port = htons(53) };
    inet_pton(AF_INET, "10.0.2.3", &dns.sin_addr);
    /* hand-made A query for example.com */
    unsigned char q[] = { 0x12, 0x34, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0, 0, 1, 0, 1 };
    char buf[512];
    CHECK(recv(fd, buf, sizeof buf, 0) == -1 && errno == EAGAIN, "empty udp recv should be EAGAIN");
    CHECK(sendto(fd, q, sizeof q, 0, (void *)&dns, sizeof dns) == (ssize_t)sizeof q, "sendto");
    struct pollfd p = { fd, POLLIN, 0 };
    int pr = poll(&p, 1, 5000);
    CHECK(pr == 1, "udp poll pr=%d", pr);
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    ssize_t r = recvfrom(fd, buf, sizeof buf, 0, (void *)&from, &fl);
    CHECK(r > 12 && (unsigned char)buf[0] == 0x12 && from.sin_port == htons(53), "udp reply r=%zd", r);
    printf("udp: dns reply %zd bytes\n", r);
    /* connected UDP + getsockname (Firefox's local-address probe) */
    int c = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in far = { .sin_family = AF_INET, .sin_port = htons(9) };
    inet_pton(AF_INET, "8.8.8.8", &far.sin_addr);
    CHECK(connect(c, (void *)&far, sizeof far) == 0, "udp connect");
    struct sockaddr_in loc;
    socklen_t l = sizeof loc;
    CHECK(getsockname(c, (void *)&loc, &l) == 0 && loc.sin_addr.s_addr != 0, "udp getsockname");
    close(c);
    close(fd);
}

static void test_misc(void)
{
    int fd6 = socket(AF_INET6, SOCK_STREAM, 0);
    CHECK(fd6 < 0 && errno == EAFNOSUPPORT, "AF_INET6 errno=%d", errno);
    int nl = socket(AF_NETLINK, SOCK_RAW, 0);
    CHECK(nl < 0 && (errno == EAFNOSUPPORT || errno == EPROTONOSUPPORT), "AF_NETLINK errno=%d", errno);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int v = 1, t = 0;
    socklen_t l = sizeof t;
    CHECK(setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &v, sizeof v) == 0, "REUSEADDR");
    CHECK(getsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &t, &l) == 0 && t == 1, "get REUSEADDR=%d", t);
    l = sizeof t;
    CHECK(getsockopt(fd, SOL_SOCKET, SO_TYPE, &t, &l) == 0 && t == SOCK_STREAM, "SO_TYPE=%d", t);
    v = 65536;
    CHECK(setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &v, sizeof v) == 0 && setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &v, sizeof v) == 0, "bufs");
    v = 0x10;
    CHECK(setsockopt(fd, IPPROTO_IP, IP_TOS, &v, sizeof v) == 0, "IP_TOS");
    struct timeval tv = { 5, 0 };
    CHECK(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv) == 0 && setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv) == 0, "timeouts");
    v = 1;
    CHECK(ioctl(fd, FIONBIO, &v) == 0 && (fcntl(fd, F_GETFL) & O_NONBLOCK), "FIONBIO");
    char c;
    CHECK(recv(fd, &c, 1, 0) == -1 && errno == ENOTCONN, "recv unconnected errno=%d", errno);
    struct sockaddr_in sa = { .sin_family = AF_INET };
    int lr = listen(fd, 5);
    printf("listen on TCP: %s (Monis TCP has no passive open)\n", lr ? strerror(errno) : "ok");
    (void)sa;
    close(fd);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *host = argc > 1 ? argv[1] : "example.com";
    printf("nettest: start\n");
    test_misc();
    test_udp();
    test_blocking(host);
    test_nonblocking(host);
    test_epoll(host);
    test_refused();
    printf(fails ? "nettest: %d FAILURES\n" : "nettest: ALL OK (%d)\n", fails);
    return fails != 0;
}

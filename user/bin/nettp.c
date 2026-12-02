/* nettp: TCP receive throughput probe (WP-296). Boot with "autotest nettp=PORT:CONNS:BYTES"
 * (init runs it instead of the selftest): CONNS parallel connections to the QEMU host
 * (10.0.2.2:PORT) each GET /big and read BYTES bytes; prints per-connection and total
 * throughput on the serial console. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <monis.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/wait.h>

static uint64_t now_ms(void)
{
    struct sysinfo si;
    sysinfo(&si);
    return si.uptime_ms;
}

static int one(int port, long want, int id)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr = htonl(0x0A000202);
    sockopt(fd, SO_RCVTIMEO_MS, 20000);
    if (connect(fd, &sa, sizeof sa) < 0) {
        printf("NETTP conn %d: connect failed\n", id);
        return 1;
    }
    const char req[] = "GET /big HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
    write(fd, req, sizeof req - 1);
    static uint8_t buf[16384];
    long got = 0;
    uint64_t t0 = now_ms();
    while (got < want) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0)
            break;
        got += n;
    }
    uint64_t dt = now_ms() - t0;
    if (!dt)
        dt = 1;
    printf("NETTP conn %d: %ld bytes in %llu ms = %llu kbit/s\n", id, got, (unsigned long long)dt,
           (unsigned long long)((uint64_t)got * 8 / dt));
    close(fd);
    return got >= want ? 0 : 2;
}

int main(void)
{
    struct sysinfo si;
    sysinfo(&si);
    const char *p = strstr(si.cmdline, "nettp=");
    int port = 8000, conns = 1;
    long bytes = 8L << 20;
    if (p) {
        p += 6;
        port = atoi(p);
        const char *q = strchr(p, ':');
        if (q) {
            conns = atoi(q + 1);
            q = strchr(q + 1, ':');
            if (q)
                bytes = atol(q + 1);
        }
    }
    if (conns < 1)
        conns = 1;
    if (conns > 32)
        conns = 32;
    sleep(2); /* let DHCP finish */
    printf("NETTP start port=%d conns=%d bytes=%ld\n", port, conns, bytes);
    uint64_t t0 = now_ms();
    for (int i = 0; i < conns; i++) {
        if (fork() == 0)
            _exit(one(port, bytes, i));
    }
    int bad = 0, st;
    while (wait(&st) > 0)
        bad |= st != 0;
    uint64_t dt = now_ms() - t0;
    if (!dt)
        dt = 1;
    printf("NETTP total: %ld bytes in %llu ms = %llu kbit/s%s\n", bytes * conns, (unsigned long long)dt,
           (unsigned long long)((uint64_t)bytes * conns * 8 / dt), bad ? " (SOME FAILED)" : "");
    sleep(4); /* let the kernel retire the connections so it prints their statistics */
    printf("NETTP done\n");
    return 0;
}

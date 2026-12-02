/* nslookup: resolve a hostname to an IPv4 address. */
#include <stdio.h>
#include <monis/i18n.h>
#include <string.h>
#include <netdb.h>
#include <arpa/inet.h>

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, T("usage: nslookup name\n"));
        return 1;
    }
    uint32_t addr;
    int r = resolve_host(argv[1], &addr);
    if (r < 0) {
        fprintf(stderr, T("nslookup: %s: %s\n"), argv[1], strerror(-r));
        return 1;
    }
    printf(T("Name: %s\n"), argv[1]);
    printf(T("Address: %s\n"), inet_ntoa(addr));
    return 0;
}

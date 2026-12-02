/* ifconfig: prints the state of the (single) network interface. */
#include <stdio.h>
#include <monis/i18n.h>
#include <string.h>
#include <monis.h>
#include <netinet/in.h>
#include <arpa/inet.h>

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    struct netinfo ni;
    memset(&ni, 0, sizeof ni);
    if (netinfo(&ni) < 0) {
        perror("ifconfig: netinfo");
        return 1;
    }

    if (!(ni.flags & NET_PRESENT)) {
        printf(T("no network card\n"));
        return 0;
    }

    char driver[29];
    memcpy(driver, ni.driver, sizeof ni.driver);
    driver[sizeof driver - 1] = '\0';

    printf(T("driver: %s\n"), driver[0] ? driver : T("unknown"));
    printf(T("mac: %02x:%02x:%02x:%02x:%02x:%02x\n"),
           ni.mac[0], ni.mac[1], ni.mac[2], ni.mac[3], ni.mac[4], ni.mac[5]);
    printf(T("link: %s\n"), (ni.flags & NET_LINK) ? T("up") : T("down"));
    printf(T("mtu: %u\n"), ni.mtu);

    if (!(ni.flags & NET_CONFIGURED)) {
        printf(T("waiting for DHCP\n"));
    } else {
        printf(T("inet: %s\n"), inet_ntoa(ni.ip));
        printf(T("mask: %s\n"), inet_ntoa(ni.mask));
        printf(T("gateway: %s\n"), inet_ntoa(ni.gateway));
        printf(T("dns: %s\n"), inet_ntoa(ni.dns));
        printf(T("lease: %u s\n"), ni.lease_s);
    }

    printf(T("rx: %llu packets, %llu bytes\n"),
           (unsigned long long)ni.rx_packets, (unsigned long long)ni.rx_bytes);
    printf(T("tx: %llu packets, %llu bytes\n"),
           (unsigned long long)ni.tx_packets, (unsigned long long)ni.tx_bytes);
    return 0;
}

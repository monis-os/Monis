/* ifconfig: prints the state of the (single) network interface. */
#include <stdio.h>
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
        printf("no network card\n");
        return 0;
    }

    char driver[29];
    memcpy(driver, ni.driver, sizeof ni.driver);
    driver[sizeof driver - 1] = '\0';

    printf("driver: %s\n", driver[0] ? driver : "unknown");
    printf("mac: %02x:%02x:%02x:%02x:%02x:%02x\n",
           ni.mac[0], ni.mac[1], ni.mac[2], ni.mac[3], ni.mac[4], ni.mac[5]);
    printf("link: %s\n", (ni.flags & NET_LINK) ? "up" : "down");
    printf("mtu: %u\n", ni.mtu);

    if (!(ni.flags & NET_CONFIGURED)) {
        printf("waiting for DHCP\n");
    } else {
        printf("inet: %s\n", inet_ntoa(ni.ip));
        printf("mask: %s\n", inet_ntoa(ni.mask));
        printf("gateway: %s\n", inet_ntoa(ni.gateway));
        printf("dns: %s\n", inet_ntoa(ni.dns));
        printf("lease: %u s\n", ni.lease_s);
    }

    printf("rx: %llu packets, %llu bytes\n",
           (unsigned long long)ni.rx_packets, (unsigned long long)ni.rx_bytes);
    printf("tx: %llu packets, %llu bytes\n",
           (unsigned long long)ni.tx_packets, (unsigned long long)ni.tx_bytes);
    return 0;
}

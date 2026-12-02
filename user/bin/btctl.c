/* WP-304: btctl - Bluetooth HCI controller, scan, connect, and peer utility. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <monis.h>
#include <monis/i18n.h>

static int print_proc_bt(void)
{
    int fd = open("/proc/bluetooth", O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "btctl: /proc/bluetooth unavailable\n");
        return 1;
    }
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 1;
    buf[n] = '\0';
    printf("%s", buf);
    return 0;
}

static int parse_bdaddr(const char *s, uint8_t out[6])
{
    unsigned b[6];
    if (sscanf(s, "%x:%x:%x:%x:%x:%x", &b[5], &b[4], &b[3], &b[2], &b[1], &b[0]) != 6)
        return -1;
    for (int i = 0; i < 6; i++)
        out[i] = (uint8_t)b[i];
    return 0;
}

int main(int argc, char **argv)
{
    const char *cmd = (argc > 1) ? argv[1] : "status";
    if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0 || strcmp(cmd, "help") == 0) {
        printf("Usage: btctl [status|on|off|scan|connect <XX:XX:XX:XX:XX:XX>|disconnect]\n");
        return 0;
    }
    if (strcmp(cmd, "on") == 0 || strcmp(cmd, "off") == 0) {
        int on = strcmp(cmd, "on") == 0 ? 1 : 0;
        int r = bt_sys(BT_RADIO, &on, 0);
        printf("btctl: radio %s -> %s (%d)\n", on ? "ON" : "OFF", r == 0 ? "ok" : "failed", r);
        return r == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "scan") == 0) {
        int r = bt_sys(BT_SCAN, NULL, 0);
        if (r < 0) {
            printf("btctl: scan failed (%d) - no active USB Bluetooth controller or HCI error\n", r);
            return 1;
        }
        printf("Scanning for Bluetooth devices (5s)...\n");
        for (int i = 0; i < 25; i++) {
            msleep(200);
            struct bt_status st;
            if (bt_sys(BT_STATUS, &st, 1) == 0 && !st.scanning)
                break;
        }
        struct bt_peer_info peers[16];
        int n = bt_sys(BT_RESULTS, peers, 16);
        if (n <= 0) {
            printf("No nearby Bluetooth devices found.\n");
            return 0;
        }
        for (int i = 0; i < n; i++) {
            printf("  %02X:%02X:%02X:%02X:%02X:%02X  RSSI %d  %s%s\n",
                   peers[i].bdaddr[5], peers[i].bdaddr[4], peers[i].bdaddr[3],
                   peers[i].bdaddr[2], peers[i].bdaddr[1], peers[i].bdaddr[0],
                   (int)peers[i].rssi, peers[i].name,
                   peers[i].connected ? " [connected]" : "");
        }
        return 0;
    }
    if (strcmp(cmd, "connect") == 0 && argc >= 3) {
        uint8_t bd[6];
        if (parse_bdaddr(argv[2], bd) < 0) {
            fprintf(stderr, "btctl: invalid MAC address '%s'\n", argv[2]);
            return 1;
        }
        int r = bt_sys(BT_CONNECT, bd, 6);
        printf("btctl: connect %s -> %s (%d)\n", argv[2], r == 0 ? "initiated" : "failed", r);
        return r == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "disconnect") == 0) {
        int r = bt_sys(BT_DISCONNECT, NULL, 0);
        printf("btctl: disconnect -> %d\n", r);
        return r == 0 ? 0 : 1;
    }
    return print_proc_bt();
}

/* wifi: Wi-Fi station control -- status, scan, connect, disconnect.
 * Scanning and connecting are asynchronous in the kernel: this command
 * starts them and polls WIFI_STATUS until they settle. */
#include <stdio.h>
#include <monis/i18n.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <monis.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static const char *state_name(uint32_t s)
{
    switch (s) {
    case WIFI_S_NONE:       return T("no card");
    case WIFI_S_IDLE:       return T("idle");
    case WIFI_S_SCANNING:   return T("scanning");
    case WIFI_S_CONNECTING: return T("connecting");
    case WIFI_S_CONNECTED:  return T("connected");
    default:                return T("unknown");
    }
}

static const char *security_name(int sec)
{
    switch (sec) {
    case WIFI_OPEN: return "OPEN";
    case WIFI_WPA2: return T("WPA2");
    default:        return T("unsupported");
    }
}

/* rssi is dB above the noise floor; turn it into 0..4 bars, roughly like a phone's */
static int signal_bars(int rssi)
{
    if (rssi >= 40) return 4;
    if (rssi >= 30) return 3;
    if (rssi >= 20) return 2;
    if (rssi >= 10) return 1;
    return 0;
}

static void print_bars(int rssi)
{
    int bars = signal_bars(rssi);
    for (int i = 0; i < 4; i++)
        putchar(i < bars ? '#' : '.');
}

static int no_card(struct wifi_status *st)
{
    if (wifi(WIFI_STATUS, st, 1) < 0) {
        perror("wifi: status");
        exit(1);
    }
    if (st->state == WIFI_S_NONE) {
        printf(T("No supported Wi-Fi card (Atheros AR9285 and Intel AX201 only)\n"));
        if (st->message[0])
            printf("%s\n", st->message);
        printf(T("(run `lspci` to see every chip in this machine)\n"));
        return 1;
    }
    return 0;
}

static int cmd_status(void)
{
    struct wifi_status st;
    if (no_card(&st))
        return 0;
    printf(T("chip: %s\n"), st.chip);
    printf(T("state: %s\n"), state_name(st.state));
    if (st.state >= WIFI_S_CONNECTING) {
        printf(T("network: %s\n"), st.ssid);
        printf(T("channel: %u\n"), st.channel);
        printf("signal: ");
        print_bars(st.rssi);
        printf(" (%d dB)\n", st.rssi);
    }
    if (st.state == WIFI_S_CONNECTED)
        printf(T("speed: %u.%u Mbit/s\n"), st.rate_kbps / 1000, (st.rate_kbps / 100) % 10);
    if (st.message[0])
        printf(T("message: %s\n"), st.message);
    if (st.counters[0])
        printf("%s", st.counters);
    return 0;
}

static int bss_cmp(const void *a, const void *b)
{
    const struct wifi_bss *x = a, *y = b;
    return (int)y->rssi - (int)x->rssi;           /* strongest signal first */
}

/* starts a scan (or joins one already running) and waits for it to finish,
 * printing a small spinner while it does */
static void wait_scan(struct wifi_status *st)
{
    int r = wifi(WIFI_SCAN, NULL, 0);
    if (r < 0 && errno != EBUSY) {
        perror("wifi: scan");
        exit(1);
    }
    static const char spin[] = "|/-\\";
    int i = 0;
    for (;;) {
        if (wifi(WIFI_STATUS, st, 1) < 0) {
            perror("wifi: status");
            exit(1);
        }
        if (st->state != WIFI_S_SCANNING)
            break;
        printf("\rscanning %c", spin[i++ % 4]);
        fflush(stdout);
        msleep(150);
    }
    printf("\r          \r");
    fflush(stdout);
}

static int cmd_scan(void)
{
    struct wifi_status st;
    if (no_card(&st))
        return 0;
    wait_scan(&st);

    struct wifi_bss list[32];
    int n = wifi(WIFI_RESULTS, list, 32);
    if (n < 0) {
        perror("wifi: results");
        return 1;
    }
    qsort(list, (size_t)n, sizeof list[0], bss_cmp);

    printf("%-33s %-6s %-4s %s\n", "SSID", "SIGNAL", "CH", "SECURITY");
    for (int i = 0; i < n; i++) {
        printf("%-33s ", list[i].ssid);
        print_bars(list[i].rssi);
        printf("   %4u %s\n", list[i].channel, security_name(list[i].security));
    }
    if (n == 0)
        printf(T("(no networks found)\n"));
    return 0;
}

/* reads a line from stdin with the terminal in no-echo mode, so a typed
 * password never shows up on screen; line editing (backspace) still works */
static int read_password(char *buf, size_t cap)
{
    printf(T("Password: "));
    fflush(stdout);
    int saved = tty_getmode();
    tty_setmode(TTY_CANON);
    char *r = fgets(buf, (int)cap, stdin);
    tty_setmode(saved);
    printf("\n");
    if (!r)
        return -1;
    size_t len = strlen(buf);
    if (len && buf[len - 1] == '\n')
        buf[len - 1] = 0;
    return 0;
}

/* looks up ssid in a fresh scan to see whether it needs a password */
static int network_needs_password(const char *ssid)
{
    struct wifi_status st;
    wait_scan(&st);
    struct wifi_bss list[32];
    int n = wifi(WIFI_RESULTS, list, 32);
    for (int i = 0; i < n; i++)
        if (!strcmp(list[i].ssid, ssid))
            return list[i].security != WIFI_OPEN;
    return 0;                                     /* not seen: ask nothing, let the kernel say so */
}

static int cmd_connect(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, T("usage: wifi connect SSID [PASSWORD]\n"));
        return 1;
    }
    struct wifi_status st;
    if (no_card(&st))
        return 0;

    struct wifi_connect c;
    memset(&c, 0, sizeof c);
    snprintf(c.ssid, sizeof c.ssid, "%s", argv[2]);

    if (argc >= 4) {
        snprintf(c.passphrase, sizeof c.passphrase, "%s", argv[3]);
    } else if (network_needs_password(c.ssid)) {
        if (read_password(c.passphrase, sizeof c.passphrase) < 0) {
            fprintf(stderr, T("wifi: could not read the password\n"));
            return 1;
        }
    }

    if (wifi(WIFI_CONNECT, &c, 0) < 0) {
        perror("wifi: connect");
        return 1;
    }

    printf(T("connecting to %s"), c.ssid);
    fflush(stdout);
    int last_state = -1;
    int waited;
    for (waited = 0; waited < 30000; waited += 300) {
        if (wifi(WIFI_STATUS, &st, 1) < 0) {
            perror("\nwifi: status");
            return 1;
        }
        if ((int)st.state != last_state) {
            printf("\n%s", st.message[0] ? st.message : state_name(st.state));
            fflush(stdout);
            last_state = (int)st.state;
        } else {
            putchar('.');
            fflush(stdout);
        }
        if (st.state == WIFI_S_CONNECTED || st.state == WIFI_S_IDLE)
            break;
        msleep(300);
    }
    printf("\n");

    if (st.state != WIFI_S_CONNECTED) {
        printf(T("failed: %s\n"), st.message[0] ? st.message : T("timed out"));
        return 1;
    }

    struct netinfo ni;
    memset(&ni, 0, sizeof ni);
    for (waited = 0; waited < 15000; waited += 300) {
        if (netinfo(&ni) == 0 && (ni.flags & NET_CONFIGURED))
            break;
        msleep(300);
    }
    if (ni.flags & NET_CONFIGURED)
        printf(T("connected to %s, ip %s\n"), st.ssid, inet_ntoa(ni.ip));
    else
        printf(T("connected to %s, waiting for DHCP\n"), st.ssid);
    return 0;
}

static int cmd_disconnect(void)
{
    struct wifi_status st;
    if (no_card(&st))
        return 0;
    if (wifi(WIFI_DISCONNECT, NULL, 0) < 0) {
        perror("wifi: disconnect");
        return 1;
    }
    printf(T("disconnected\n"));
    return 0;
}

/* the driver keeps the last 64 link events (Intel: bring-up log); this prints them */
static int cmd_log(void)
{
    static char buf[8192];
    int n = wifi(WIFI_LOG, buf, sizeof buf - 1);
    if (n < 0) {
        perror("wifi: log");
        return 1;
    }
    if (n == 0) {
        printf(T("(no Wi-Fi log)\n"));
        return 0;
    }
    buf[n] = 0;
    fputs(buf, stdout);
    return 0;
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "status";
    if (!strcmp(cmd, "log"))
        return cmd_log();
    if (!strcmp(cmd, "status"))
        return cmd_status();
    if (!strcmp(cmd, "scan"))
        return cmd_scan();
    if (!strcmp(cmd, "connect"))
        return cmd_connect(argc, argv);
    if (!strcmp(cmd, "disconnect"))
        return cmd_disconnect();
    fprintf(stderr, T("usage: wifi [status|log|scan|connect SSID [PASSWORD]|disconnect]\n"));
    return 1;
}

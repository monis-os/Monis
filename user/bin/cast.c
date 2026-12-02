/*
 * Monis Wireless Display Cast CLI Utility (/bin/cast)
 * Allows users and scripts to discover nearby Smart TVs, start/stop wireless
 * display mirroring clamped to 60 FPS, and inspect live streaming telemetry.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <monis/abi.h>
#include <monis/cast.h>

static int print_proc_cast(void)
{
    int fd = open("/proc/cast", O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "cast: cannot open /proc/cast (wireless cast driver unavailable)\n");
        return 1;
    }
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        fprintf(stderr, "cast: /proc/cast is empty\n");
        return 1;
    }
    buf[n] = '\0';
    printf("%s", buf);
    return 0;
}

static int send_proc_command(const char *cmd)
{
    int fd = open("/proc/cast", O_WRONLY);
    if (fd < 0) {
        fprintf(stderr, "cast: cannot open /proc/cast for control\n");
        return 1;
    }
    ssize_t w = write(fd, cmd, strlen(cmd));
    close(fd);
    return (w >= 0) ? 0 : 1;
}

static void print_usage(const char *prog)
{
    printf("Monis Wireless Display Streaming Utility\n");
    printf("Usage: %s [command] [options]\n\n", prog);
    printf("Commands:\n");
    printf("  status                 Show wireless casting status and discovered TVs (default)\n");
    printf("  scan, discover         Probe Wi-Fi subnet (SSDP/mDNS) for Smart TVs\n");
    printf("  start <ip> [port]      Start wireless screen mirroring to TV (default port: 7236)\n");
    printf("  stop                   Stop wireless screen streaming\n");
    printf("  frame                  Send a single screen capture test frame\n");
    printf("  help, --help, -h       Display this help message\n\n");
    printf("Example:\n");
    printf("  %s scan\n", prog);
    printf("  %s start 192.168.1.150\n", prog);
    printf("  %s status\n", prog);
    printf("  %s stop\n", prog);
}

int main(int argc, char **argv)
{
    const char *cmd = (argc > 1) ? argv[1] : "status";

    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) {
        print_usage(argv[0]);
        return 0;
    }

    if (strcmp(cmd, "status") == 0) {
        return print_proc_cast();
    }

    if (strcmp(cmd, "scan") == 0 || strcmp(cmd, "discover") == 0) {
        printf("Probing Wi-Fi subnet via SSDP and mDNS broadcasts for Smart TVs...\n");
        send_proc_command("discover");
        return print_proc_cast();
    }

    if (strcmp(cmd, "start") == 0) {
        if (argc < 3) {
            fprintf(stderr, "Error: missing target IP address\n");
            fprintf(stderr, "Usage: %s start <ip> [port]\n", argv[0]);
            return 1;
        }
        char line[128];
        if (argc >= 4)
            snprintf(line, sizeof(line), "start %s %s", argv[2], argv[3]);
        else
            snprintf(line, sizeof(line), "start %s 7236", argv[2]);

        printf("Starting wireless display stream to %s (clamped to 60 FPS)...\n", argv[2]);
        if (send_proc_command(line) != 0) {
            fprintf(stderr, "Error: failed to start streaming\n");
            return 1;
        }
        printf("Wireless screen mirroring successfully active!\n\n");
        return print_proc_cast();
    }

    if (strcmp(cmd, "stop") == 0) {
        printf("Stopping wireless display streaming...\n");
        if (send_proc_command("stop") != 0) {
            fprintf(stderr, "Error: failed to stop streaming\n");
            return 1;
        }
        printf("Wireless screen streaming stopped.\n");
        return 0;
    }

    if (strcmp(cmd, "frame") == 0) {
        send_proc_command("frame");
        printf("Test frame transmitted.\n");
        return 0;
    }

    fprintf(stderr, "Unknown command '%s'. Run '%s help' for usage.\n", cmd, argv[0]);
    return 1;
}

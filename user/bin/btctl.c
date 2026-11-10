/* WP-304: btctl - Bluetooth HCI controller and peer inspection utility. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <monis/i18n.h>

static int print_proc_bt(void)
{
    int fd = open("/proc/bluetooth", O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "btctl: /proc/bluetooth okunamadi (cannot read /proc/bluetooth)\n");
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

int main(int argc, char **argv)
{
    const char *cmd = (argc > 1) ? argv[1] : "status";
    if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0 || strcmp(cmd, "help") == 0) {
        printf("Kullanim / Usage: btctl [status|list|scan|devices]\n");
        printf("  status   Bluetooth HCI denetleyici durumunu goster (Show HCI controller status)\n");
        printf("  list     Aktif Bluetooth bagdastiricilarini listele (List HCI controllers)\n");
        printf("  scan     Cevredeki Bluetooth aygitlarini tara (Scan for nearby peers)\n");
        printf("  devices  Kesfedilen Bluetooth aygitlarini listele (List discovered peers)\n");
        return 0;
    }
    return print_proc_bt();
}

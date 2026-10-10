/* lsusb: the USB devices the kernel found, from /proc/usb (rewritten at boot and on every plug or unplug).
 * Line format: CONTROLLER PORT SPEED VVVV:PPPP CC DRIVER NAME   ("-" = no driver) */
#include <stdio.h>
#include <string.h>
#include <monis/i18n.h>

static const char *class_name(unsigned c)
{
    switch (c) {
    case 0x00: return "iface";
    case 0x01: return "audio";
    case 0x02: return "comm";
    case 0x03: return "hid";
    case 0x07: return "printer";
    case 0x08: return "storage";
    case 0x09: return "hub";
    case 0x0E: return "video";
    case 0xE0: return "wireless";
    case 0xEF: return "misc";
    case 0xFF: return "vendor";
    default: return "other";
    }
}

int main(void)
{
    FILE *f = fopen("/proc/usb", "r");
    if (!f) {
        fprintf(stderr, "%s", T("lsusb: cannot read /proc/usb\n"));
        return 1;
    }
    char line[200];
    int n = 0;
    printf("%-12s %-5s %-5s %-9s %-8s %-7s %s\n", "CONTROLLER", "PORT", "SPEED", "ID", "CLASS", "DRIVER", "NAME");
    while (fgets(line, sizeof line, f)) {
        char ctl[24], path[24], speed[8], drv[24], name[64] = "";
        unsigned vid, pid, cls;
        int got = sscanf(line, "%23s %23s %7s %x:%x %x %23s %63[^\n]", ctl, path, speed, &vid, &pid, &cls, drv, name);
        if (got < 7)
            continue;
        printf("%-12s %-5s %-5s %04x:%04x %-8s %-7s %.30s\n", ctl, path, speed, vid, pid, class_name(cls), drv,
               got == 8 ? name : "");
        n++;
    }
    fclose(f);
    if (!n)
        printf("%s", T("(no USB devices)\n"));
    return 0;
}

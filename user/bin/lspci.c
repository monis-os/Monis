/* lspci: the machine's PCI chips, from /proc/pci (written by the kernel after boot).
 * Line format: BB:DD.F VVVV:DDDD SSSS:SSSS CCSSPP class driver   ("-" = no driver) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <monis/i18n.h>

static const struct { unsigned id; const char *name; } vendors[] = {
    { 0x8086, "Intel" },        { 0x168c, "Atheros/Qualcomm" }, { 0x14e4, "Broadcom" },
    { 0x10ec, "Realtek" },      { 0x10de, "NVIDIA" },           { 0x197b, "JMicron" },
    { 0x1814, "Ralink" },       { 0x11ab, "Marvell" },          { 0x1002, "AMD/ATI" },
    { 0x1022, "AMD" },          { 0x1234, "QEMU" },             { 0x1af4, "Red Hat virtio" },
    { 0x15ad, "VMware" },       { 0x80ee, "VirtualBox" },       { 0x1969, "Atheros" },
    { 0x1106, "VIA" },          { 0x104c, "Texas Instruments" },
};

static const char *vendor_name(unsigned id)
{
    for (size_t i = 0; i < sizeof vendors / sizeof vendors[0]; i++)
        if (vendors[i].id == id)
            return vendors[i].name;
    return "unknown";
}

int main(void)
{
    FILE *f = fopen("/proc/pci", "r");
    if (!f) {
        fprintf(stderr, "%s", T("lspci: cannot read /proc/pci\n"));
        return 1;
    }
    char line[256];
    int n = 0, wifi = 0;
    printf("%-8s %-9s %-16s %-6s %-18s %s\n", "SLOT", "ID", "VENDOR", "CLASS", "TYPE", "DRIVER");
    while (fgets(line, sizeof line, f)) {
        char slot[16], cls[16], type[40], drv[48];
        unsigned vid, did, svid, sdid;
        int used = 0;
        if (sscanf(line, "%15s %x:%x %x:%x %15s %39s %47s%n", slot, &vid, &did, &svid, &sdid, cls, type, drv, &used) < 8)
            continue;
        int is_wifi = !strncmp(cls, "0280", 4);
        printf("%-8s %04x:%04x %-16s %-6s %-18s %s%s%s\n", slot, vid, did, vendor_name(vid), cls, type,
               strcmp(drv, "-") ? drv : T("no driver"), is_wifi ? "   <- Wi-Fi" : "",
               "");
        if (used > 0 && line[used] && line[used] != 10)
            printf("         detail:%s", line + used);   /* rREV and the raw BARs, WP-295 */
        if (svid || sdid)
            printf("         subsystem %04x:%04x\n", svid, sdid);
        n++;
        wifi += is_wifi;
    }
    fclose(f);
    printf(n == 1 ? T("%d PCI function") : T("%d PCI functions"), n);
    if (!wifi)
        printf("%s", T("; no wireless (0x0280) device found: check Fn+F2 / BIOS WLAN switch"));
    printf("\n");
    return 0;
}

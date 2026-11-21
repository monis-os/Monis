/* user/bin/nvinfo.c - Monis NVIDIA GPU & DRM Diagnostic Utility (/bin/nvinfo)
 * Usage:
 *   nvinfo          Print /proc/nv and /proc/dri status
 *   nvinfo --save   Save full GPU diagnostic report to /home/nvdiag.txt
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

static void dump_file(const char *path, FILE *out)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(out, "%s: (not present)\n", path);
        return;
    }
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        fwrite(buf, 1, n, out);
    fclose(f);
}

int main(int argc, char **argv)
{
    int save = (argc > 1 && strcmp(argv[1], "--save") == 0);
    FILE *out = stdout;
    if (save) {
        out = fopen("/home/nvdiag.txt", "w");
        if (!out) {
            printf("nvinfo: cannot open /home/nvdiag.txt\n");
            return 1;
        }
    }

    fprintf(out, "=== Monis NVIDIA GPU Telemetry (/proc/nv) ===\n");
    dump_file("/proc/nv", out);
    fprintf(out, "\n=== Monis DRM/KMS Subsystem (/proc/dri) ===\n");
    dump_file("/proc/dri", out);
    fprintf(out, "\n=== GSP Firmware Logs (/proc/nvlog) ===\n");
    dump_file("/proc/nvlog", out);
    fprintf(out, "\n=== PCI GPU Devices (/proc/gpu) ===\n");
    dump_file("/proc/gpu", out);

    if (save) {
        fclose(out);
        printf("Saved NVIDIA diagnostic report to /home/nvdiag.txt\n");
    }
    return 0;
}

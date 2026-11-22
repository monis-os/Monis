#include <stdio.h>
#include <monis/i18n.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <monis.h>

/* 11-line ASCII art logo of the letter M (width 16, bold cyan, ASCII only) */
static const char *logo[] = {
    "  __        __  ",
    " /  \\      /  \\ ",
    "/ /\\ \\    / /\\ \\",
    "| | \\ \\  / / | |",
    "| |  \\ \\/ /  | |",
    "| |   \\  /   | |",
    "| |    \\/    | |",
    "| |          | |",
    "| |          | |",
    "| |          | |",
    "|_|          |_|"
};

static void trim(char *s) {
    if (!s) return;
    int len = (int)strlen(s);
    while (len > 0 && ((unsigned char)s[len - 1] <= ' ')) {
        s[len - 1] = '\0';
        len--;
    }
    int start = 0;
    while (s[start] && (unsigned char)s[start] <= ' ') {
        start++;
    }
    if (start > 0) {
        memmove(s, s + start, len - start + 1);
    }
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    struct utsname u;
    memset(&u, 0, sizeof(u));
    uname(&u);

    struct sysinfo si;
    memset(&si, 0, sizeof(si));
    sysinfo(&si);

    struct procinfo pi[64];
    memset(pi, 0, sizeof(pi));
    int pcount = proclist(pi, 64);

    int rows = 25, cols = 80;
    if (tty_winsize(&rows, &cols) != 0 || rows <= 0 || cols <= 0) {
        rows = 25;
        cols = 80;
    }

    (void)gettime(NULL);

    char node_buf[36];
    memset(node_buf, 0, sizeof(node_buf));
    memcpy(node_buf, u.nodename, sizeof(u.nodename));
    trim(node_buf);

    char rel_buf[36];
    memset(rel_buf, 0, sizeof(rel_buf));
    memcpy(rel_buf, u.release, sizeof(u.release));
    trim(rel_buf);

    char ver_buf[68];
    memset(ver_buf, 0, sizeof(ver_buf));
    memcpy(ver_buf, u.version, sizeof(u.version));
    trim(ver_buf);

    char km_buf[16];
    memset(km_buf, 0, sizeof(km_buf));
    memcpy(km_buf, si.keymap, sizeof(si.keymap));
    trim(km_buf);

    const char *host = (node_buf[0] != '\0') ? node_buf : "monis";
    char user_host[48];
    snprintf(user_host, sizeof(user_host), "root@%s", host);

    char dashes[48];
    size_t ulen = strlen(user_host);
    if (ulen >= sizeof(dashes)) ulen = sizeof(dashes) - 1;
    for (size_t i = 0; i < ulen; i++) dashes[i] = '-';
    dashes[ulen] = '\0';

    const char *rel = (rel_buf[0] != '\0') ? rel_buf : "0.1";
    const char *ver = (ver_buf[0] != '\0') ? ver_buf : "#1";

    uint64_t uptime_sec = si.uptime_ms / 1000;
    unsigned long h = (unsigned long)(uptime_sec / 3600);
    unsigned long m = (unsigned long)((uptime_sec % 3600) / 60);
    unsigned long s = (unsigned long)(uptime_sec % 60);

    int nprocs = 0;
    for (int i = 0; i < pcount; i++) {
        if (pi[i].pid != 0 && pi[i].state != PROC_ZOMBIE) {
            nprocs++;
        }
    }
    if (nprocs <= 0) {
        nprocs = (si.nprocs > 0) ? (int)si.nprocs : 1;
    }

    char cpu[64];
    memset(cpu, 0, sizeof(cpu));
    if (si.cpu_brand[0]) {
        memcpy(cpu, si.cpu_brand, sizeof(si.cpu_brand));
    } else if (si.cpu_vendor[0]) {
        memcpy(cpu, si.cpu_vendor, sizeof(si.cpu_vendor));
    } else {
        strcpy(cpu, "x86_64");
    }
    trim(cpu);

    char mhz_str[48];
    int mhz_len = snprintf(mhz_str, sizeof(mhz_str), " (%ux, %u MHz)",
                           si.ncpus > 0 ? (unsigned int)si.ncpus : 1u, (unsigned int)si.cpu_mhz);
    int max_brand = 62 - 5 - mhz_len;
    if (max_brand > 0 && (int)strlen(cpu) > max_brand) {
        cpu[max_brand] = '\0';
    }

    unsigned long total_mib = (unsigned long)(si.total_ram / (1024 * 1024));
    unsigned long used_mib = (si.total_ram > si.free_ram) ?
        (unsigned long)((si.total_ram - si.free_ram) / (1024 * 1024)) : 0;

    const char *km = (km_buf[0] != '\0') ? km_buf : "us";

    const char *disp_mode = (si.flags & SYSINFO_GUI) ? T("desktop") : T("text mode");
    char uptxt[48];
    snprintf(uptxt, sizeof uptxt, T("%luh %lum %lus"), h, m, s);

    char nvme_line[80] = "";
    {
        FILE *nf = fopen("/proc/nvme", "r");
        if (nf) {
            char nl[128], mod[48] = "", cap[32] = "";
            while (fgets(nl, sizeof nl, nf)) {
                trim(nl);
                if (strncmp(nl, "Model    : ", 11) == 0)
                    snprintf(mod, sizeof mod, "%s", nl + 11);
                else if (strncmp(nl, "Capacity : ", 11) == 0) {
                    snprintf(cap, sizeof cap, "%s", nl + 11);
                    char *p = strchr(cap, '(');
                    if (p) *p = 0;
                    trim(cap);
                }
            }
            fclose(nf);
            if (mod[0])
                snprintf(nvme_line, sizeof nvme_line, "%s (%s)", mod, cap[0] ? cap : "NVMe");
        }
    }

    char gpu_line[96] = "";
    {
        FILE *gf = fopen("/proc/nv", "r");
        if (gf) {
            char gl[128], gname[64] = "";
            int gtemp = 0, gvram = 0;
            while (fgets(gl, sizeof gl, gf)) {
                trim(gl);
                if (strncmp(gl, "GPU      : ", 11) == 0) {
                    snprintf(gname, sizeof gname, "%s", gl + 11);
                    char *par = strchr(gname, '(');
                    if (par && par > gname) par[-1] = 0;
                } else if (strncmp(gl, "VRAM     : ", 11) == 0) {
                    gvram = atoi(gl + 11);
                } else if (strncmp(gl, "Thermal  : ", 11) == 0) {
                    gtemp = atoi(gl + 11);
                }
            }
            fclose(gf);
            if (gname[0]) {
                if (gvram > 0 && gtemp > 0)
                    snprintf(gpu_line, sizeof gpu_line, "%s [%d MiB, %d C]", gname, gvram, gtemp);
                else if (gtemp > 0)
                    snprintf(gpu_line, sizeof gpu_line, "%s [%d C]", gname, gtemp);
                else
                    snprintf(gpu_line, sizeof gpu_line, "%s", gname);
            }
        } else {
            FILE *df = fopen("/proc/dri", "r");
            if (df) {
                char dl[128];
                while (fgets(dl, sizeof dl, df)) {
                    trim(dl);
                    if (strncmp(dl, "Driver   : ", 11) == 0) {
                        snprintf(gpu_line, sizeof gpu_line, "%s", dl + 11);
                        break;
                    }
                }
                fclose(df);
            }
        }
    }

    char info[14][128];
    int ninfo = 12;
    snprintf(info[0], sizeof(info[0]), "\033[1m%s\033[0m", user_host);
    snprintf(info[1], sizeof(info[1]), "%s", dashes);
    snprintf(info[2], sizeof(info[2]), "\033[1;36m%s:\033[0m Monis %s x86_64", T("OS"), rel);
    snprintf(info[3], sizeof(info[3]), "\033[1;36m%s:\033[0m %s %s", T("Kernel"), rel, ver);
    snprintf(info[4], sizeof(info[4]), "\033[1;36m%s:\033[0m %s", T("Uptime"), uptxt);
    snprintf(info[5], sizeof(info[5]), "\033[1;36m%s:\033[0m %d", T("Processes"), nprocs);
    snprintf(info[6], sizeof(info[6]), "\033[1;36m%s:\033[0m msh", T("Shell"));
    snprintf(info[7], sizeof(info[7]), "\033[1;36m%s:\033[0m %dx%d", T("Terminal"), cols, rows);
    snprintf(info[8], sizeof(info[8]), "\033[1;36m%s:\033[0m %ux%u %s", T("Display"),
             (unsigned int)si.screen_w, (unsigned int)si.screen_h, disp_mode);
    snprintf(info[9], sizeof(info[9]), "\033[1;36m%s:\033[0m %s%s", T("CPU"), cpu, mhz_str);
    snprintf(info[10], sizeof(info[10]), "\033[1;36m%s:\033[0m %lu MiB / %lu MiB", T("Memory"), used_mib, total_mib);
    snprintf(info[11], sizeof(info[11]), "\033[1;36m%s:\033[0m %s", T("Keymap"), km);
    if (gpu_line[0]) {
        snprintf(info[ninfo], sizeof(info[ninfo]), "\033[1;36m%s:\033[0m %s", "GPU", gpu_line);
        ninfo++;
    }
    if (nvme_line[0]) {
        snprintf(info[ninfo], sizeof(info[ninfo]), "\033[1;36m%s:\033[0m %s", "NVMe", nvme_line);
        ninfo++;
    }

    int nlogo = (int)(sizeof(logo) / sizeof(logo[0]));
    int lines = (ninfo > nlogo) ? ninfo : nlogo;
    for (int i = 0; i < lines; i++) {
        const char *l = (i < nlogo) ? logo[i] : "                ";
        const char *inf = (i < ninfo) ? info[i] : "";
        printf("\033[1;36m%s\033[0m  %s\n", l, inf);
    }

    printf("\033[40m  \033[41m  \033[42m  \033[43m  \033[44m  \033[45m  \033[46m  \033[47m  \033[0m\n");
    printf("\033[100m  \033[101m  \033[102m  \033[103m  \033[104m  \033[105m  \033[106m  \033[107m  \033[0m\n");

    return 0;
}
